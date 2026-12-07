#include "bsp_browser.hpp"

#include <algorithm>

#include <QHostAddress>
#include <QNetworkInterface>
#include <QUdpSocket>

#include "mdns.hpp"

namespace bdsm_qt {

namespace {
constexpr qint64 kTtlMs = 45000;
constexpr int kPeriodMs = 5000;
} // namespace

BspBrowser::BspBrowser(QObject *parent) : QObject(parent)
{
	clock_.start();
	periodic_.setInterval(kPeriodMs);
	burst_.setInterval(1000);
	connect(&periodic_, &QTimer::timeout, this, [this] {
		sendQuery();
		expire();
	});
	connect(&burst_, &QTimer::timeout, this, [this] {
		if (burstLeft_ > 0) {
			--burstLeft_;
			sendQuery();
		}
		if (burstLeft_ <= 0)
			burst_.stop();
	});
}

BspBrowser::~BspBrowser() { shutdown(); }

void BspBrowser::shutdown()
{
	periodic_.stop();
	burst_.stop();
	refs_ = 0;
	stopSockets();
}

void BspBrowser::acquire()
{
	if (++refs_ == 1) {
		startSockets();
		sendQuery();
		periodic_.start();
	}
}

void BspBrowser::release()
{
	if (refs_ > 0 && --refs_ == 0) {
		periodic_.stop();
		if (burstLeft_ <= 0)
			stopSockets();
	}
}

void BspBrowser::kick()
{
	bool wasIdle = refs_ == 0 && !burst_.isActive();
	if (wasIdle)
		startSockets();
	burstLeft_ = 3;
	sendQuery();
	if (!burst_.isActive())
		burst_.start();
	if (refs_ == 0) {
		// sem interessados fixos: fecha os sockets ao fim da rajada
		QTimer::singleShot(4500, this, [this] {
			if (refs_ == 0 && !burst_.isActive())
				stopSockets();
		});
	}
}

void BspBrowser::startSockets()
{
	if (query_)
		return;
	query_ = new QUdpSocket(this);
	if (query_->bind(QHostAddress::AnyIPv4, 0)) {
		connect(query_, &QUdpSocket::readyRead, this, [this] { onReadyRead(query_); });
	} else {
		query_->deleteLater();
		query_ = nullptr;
	}
	// escuta multicast (melhor esforco): se outro processo ja usa 5353 sem compartilhar, segue sem
	listen_ = new QUdpSocket(this);
	if (listen_->bind(QHostAddress::AnyIPv4, (quint16)bdsm::kMdnsPort,
			  QAbstractSocket::ShareAddress | QAbstractSocket::ReuseAddressHint)) {
		const QHostAddress group{QString::fromLatin1(bdsm::kMdnsGroup)};
		for (const QNetworkInterface &ni : QNetworkInterface::allInterfaces()) {
			auto fl = ni.flags();
			if (!(fl.testFlag(QNetworkInterface::IsUp) && fl.testFlag(QNetworkInterface::IsRunning) &&
			      fl.testFlag(QNetworkInterface::CanMulticast)) ||
			    fl.testFlag(QNetworkInterface::IsLoopBack))
				continue;
			listen_->joinMulticastGroup(group, ni);
		}
		connect(listen_, &QUdpSocket::readyRead, this, [this] { onReadyRead(listen_); });
	} else {
		listen_->deleteLater();
		listen_ = nullptr;
	}
}

void BspBrowser::stopSockets()
{
	for (QUdpSocket **s : {&query_, &listen_}) {
		if (*s) {
			(*s)->disconnect(this);
			(*s)->close();
			(*s)->deleteLater();
			*s = nullptr;
		}
	}
}

void BspBrowser::sendQuery()
{
	if (!query_)
		return;
	QByteArray pkt = QByteArray::fromStdString(
		bdsm::mdns_build_query(bdsm::bsp::kBspServiceName, bdsm::T_PTR, /*unicast=*/true));
	const QHostAddress group{QString::fromLatin1(bdsm::kMdnsGroup)};
	bool any = false;
	for (const QNetworkInterface &ni : QNetworkInterface::allInterfaces()) {
		auto fl = ni.flags();
		if (!(fl.testFlag(QNetworkInterface::IsUp) && fl.testFlag(QNetworkInterface::IsRunning) &&
		      fl.testFlag(QNetworkInterface::CanMulticast)) ||
		    fl.testFlag(QNetworkInterface::IsLoopBack))
			continue;
		bool hasV4 = false;
		for (const auto &e : ni.addressEntries())
			if (e.ip().protocol() == QAbstractSocket::IPv4Protocol)
				hasV4 = true;
		if (!hasV4)
			continue;
		query_->setMulticastInterface(ni);
		query_->writeDatagram(pkt, group, (quint16)bdsm::kMdnsPort);
		any = true;
	}
	if (!any)
		query_->writeDatagram(pkt, group, (quint16)bdsm::kMdnsPort);
}

void BspBrowser::onReadyRead(QUdpSocket *s)
{
	bool changed = false;
	int budget = 64;
	while (s && budget-- > 0 && s->hasPendingDatagrams()) {
		QByteArray data;
		data.resize((int)s->pendingDatagramSize());
		QHostAddress sender;
		quint16 port = 0;
		if (s->readDatagram(data.data(), data.size(), &sender, &port) <= 0)
			continue;
		bool ok = false;
		quint32 v4 = sender.toIPv4Address(&ok);
		std::string senderIp = ok ? QHostAddress(v4).toString().toStdString() : std::string();
		auto inst = bdsm::mdns_parse_response(std::string(data.constData(), (size_t)data.size()), senderIp,
						     bdsm::bsp::kBspServiceName);
		for (const auto &ep : bdsm::bsp::bsp_endpoints_from(inst)) {
			auto it = cache_.find(ep.name);
			if (it == cache_.end() || it->second.ep.host != ep.host || it->second.ep.port != ep.port ||
			    it->second.ep.state != ep.state || it->second.ep.link_port != ep.link_port)
				changed = true;
			cache_[ep.name] = Entry{ep, clock_.elapsed()};
		}
	}
	if (changed)
		emit this->changed();
}

void BspBrowser::expire()
{
	bool changed = false;
	qint64 now = clock_.elapsed();
	for (auto it = cache_.begin(); it != cache_.end();) {
		if (now - it->second.seenMs > kTtlMs) {
			it = cache_.erase(it);
			changed = true;
		} else {
			++it;
		}
	}
	if (changed)
		emit this->changed();
}

std::vector<bdsm::bsp::BspEndpoint> BspBrowser::endpoints() const
{
	std::vector<bdsm::bsp::BspEndpoint> out;
	qint64 now = clock_.elapsed();
	for (const auto &kv : cache_)
		if (now - kv.second.seenMs <= kTtlMs)
			out.push_back(kv.second.ep);
	std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.name < b.name; });
	return out;
}

std::optional<bdsm::bsp::BspEndpoint> BspBrowser::findByName(const std::string &name, const std::string &preferredHost) const
{
	const std::vector<bdsm::bsp::BspEndpoint> eps = endpoints();
	std::vector<std::string> names, hosts;
	for (const auto &ep : eps) {
		names.push_back(ep.name);
		hosts.push_back(ep.host);
	}
	// o nome da fonte vem do dock ("fabricante modelo" sem nome no Android); o anuncio traz so o modelo
	const int i = bdsm::bsp::match_device_name(name, names, bdsm::bsp::MakerPrefix::InWant, hosts, preferredHost);
	if (i < 0)
		return std::nullopt;
	return eps[(size_t)i];
}

std::optional<bdsm::bsp::BspEndpoint> BspBrowser::findByHost(const std::string &host) const
{
	if (host.empty())
		return std::nullopt;
	for (const auto &ep : endpoints())
		if (ep.host == host)
			return ep;
	return std::nullopt;
}

} // namespace bdsm_qt

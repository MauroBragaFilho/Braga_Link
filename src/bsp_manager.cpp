#include "bsp_manager.hpp"

#include <algorithm>

#include <obs-module.h>
#include <plugin-support.h>

#include "bsp_stream_session.hpp"

namespace bdsm_qt {

namespace {
std::atomic<BspManager *> g_instance{nullptr};
}

QString bsp_text(const char *key) { return QString::fromUtf8(obs_module_text(key)); }

void bsp_log(const QString &msg) { obs_log(LOG_INFO, "%s", msg.toUtf8().constData()); }

BspManager *BspManager::instance() { return g_instance.load(); }

BspManager::BspManager(QObject *parent) : QObject(parent)
{
	g_instance.store(this);
}

BspManager::~BspManager()
{
	shutdown();
	BspManager *self = this;
	g_instance.compare_exchange_strong(self, nullptr);
}

void BspManager::shutdown()
{
	if (down_)
		return;
	down_ = true;
	// copia: shutdown() de uma sessao nao mexe na lista, mas destroySession mexe
	std::vector<BspSession *> all = sessions_;
	for (BspSession *s : all)
		s->shutdown();
	browser_.shutdown();
}

BspSession *BspManager::createSession(IBspSink *sink, const BspConfig &cfg)
{
	if (down_)
		return nullptr;
	auto *s = new BspSession(this, sink, cfg);
	sessions_.push_back(s);
	s->start();
	return s;
}

void BspManager::destroySession(BspSession *s)
{
	if (!s)
		return;
	auto it = std::find(sessions_.begin(), sessions_.end(), s);
	if (it != sessions_.end())
		sessions_.erase(it);
	s->shutdown();
	delete s;
	emit changed();
}

std::vector<BspLiveStatus> BspManager::liveStatuses() const
{
	std::vector<BspLiveStatus> out;
	for (const BspSession *s : sessions_)
		out.push_back(s->status());
	return out;
}

std::optional<BspLiveStatus> BspManager::statusFor(const std::string &host, const std::string &deviceName) const
{
	const std::string want = bdsm::bsp::normalize_device_name(deviceName);
	std::optional<BspLiveStatus> best;
	for (const BspSession *s : sessions_) {
		BspLiveStatus st = s->status();
		bool match = (!host.empty() && st.host == host) ||
			     (!want.empty() && bdsm::bsp::normalize_device_name(st.device_name) == want);
		if (!match)
			continue;
		// prefere a que esta recebendo
		if (!best || st.state == bdsm::bsp::SessionState::Receiving)
			best = st;
	}
	return best;
}

} // namespace bdsm_qt

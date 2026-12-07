#include "bdsm_dock.hpp"

#include <QAction>
#include <QDesktopServices>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

#include <obs-module.h>

#include "device_manager.hpp"
#include "mdns_discovery.hpp"
#include "obs_bsp_integration.hpp"
#include "obs_ndi_integration.hpp"
#include "obs_scene_graph.hpp"

namespace bdsm_qt {

QString tr_(const char *key) { return QString::fromUtf8(obs_module_text(key)); }

namespace {

const char *kRed = "#e53935";
const char *kGreen = "#43a047";
const char *kAmber = "#f5a623";
const char *kGrey = "#6b6b6b";
const char *kMuted = "#9a9aa2";
const char *kOff = "#3a3a42";
const char *kHowToInstallUrl = "https://github.com/DistroAV/DistroAV/wiki/1.-Installation";

// Estilo do dock (escopo: so filhos de #bdsmDock). Escuro, vermelho para a acao principal, verde para ok.
const char *kDockStyle = R"(
#bdsmDock { background: #121214; }
#bdsmDock QLabel { color: #e8e8ec; }
#bdsmDock QLabel#title { font-size: 16px; font-weight: 700; color: #ffffff; }
#bdsmDock QLabel#subtitle, #bdsmDock QLabel#muted { color: #9a9aa2; }
#bdsmDock QFrame#bdsmCard { background: #1b1b1f; border: 1px solid #2c2c33; border-radius: 8px; }
#bdsmDock QFrame#bdsmCard[tally="PROGRAM"] { border: 2px solid #e53935; }
#bdsmDock QFrame#bdsmCard[tally="PREVIEW"] { border: 2px solid #43a047; }
#bdsmDock QPushButton { background: #26262c; color: #e8e8ec; border: 1px solid #3a3a42; border-radius: 6px; padding: 5px 10px; }
#bdsmDock QPushButton:hover { background: #30303a; }
#bdsmDock QPushButton:disabled { color: #77777f; background: #202025; border-color: #2c2c33; }
#bdsmDock QPushButton#primary { background: #e53935; color: #ffffff; border: none; font-weight: 600; }
#bdsmDock QPushButton#primary:hover { background: #ef5350; }
#bdsmDock QPushButton#primary:disabled { background: #2a2a30; color: #77777f; }
#bdsmDock QToolButton#more { background: transparent; color: #cfcfd6; border: none; border-radius: 6px; padding: 2px 8px; font-size: 16px; }
#bdsmDock QToolButton#more:hover { background: #30303a; }
#bdsmDock QToolButton#more::menu-indicator { image: none; }
#bdsmDock QLineEdit { background: #0e0e10; color: #e8e8ec; border: 1px solid #3a3a42; border-radius: 6px; padding: 5px 8px; }
#bdsmDock QScrollArea, #bdsmDock QScrollArea > QWidget > QWidget { background: transparent; }
)";

// Texto + cor do tally (a cor NUNCA e o unico indicador: sempre ha o texto).
void tallyLook(const std::string &state, const char *&color, QString &label)
{
	color = kGrey;
	label = tr_("BdsmLink.TallyOff");
	if (state == "PROGRAM") {
		color = kRed;
		label = tr_("BdsmLink.TallyProgram");
	} else if (state == "PREVIEW") {
		color = kGreen;
		label = tr_("BdsmLink.TallyPreview");
	}
}

// QLabel de uma linha que corta o texto com "..." em vez de alargar o dock.
class ElidedLabel : public QLabel {
public:
	explicit ElidedLabel(QWidget *parent = nullptr) : QLabel(parent)
	{
		setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
	}
	void setFullText(const QString &t)
	{
		if (full_ == t)
			return;
		full_ = t;
		updateGeometry();
		update();
	}
	QSize minimumSizeHint() const override { return QSize(0, fontMetrics().height() + 2); }
	QSize sizeHint() const override { return QSize(fontMetrics().horizontalAdvance(full_), fontMetrics().height() + 2); }

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		const QString shown = fontMetrics().elidedText(full_, Qt::ElideRight, width());
		style()->drawItemText(&p, rect(), Qt::AlignLeft | Qt::AlignVCenter, palette(), isEnabled(), shown,
				      foregroundRole());
	}

private:
	QString full_;
};

QString wifiClass(int level)
{
	switch (level) {
	case 4:
		return tr_("BdsmLink.Wifi.Excellent");
	case 3:
		return tr_("BdsmLink.Wifi.Good");
	case 2:
		return tr_("BdsmLink.Wifi.Fair");
	case 1:
		return tr_("BdsmLink.Wifi.Weak");
	default:
		return tr_("BdsmLink.Wifi.VeryWeak");
	}
}

void repolish(QWidget *w)
{
	w->style()->unpolish(w);
	w->style()->polish(w);
}

} // namespace

// ------------------------------------------------------------------ SignalBars / BatteryGauge
SignalBars::SignalBars(QWidget *parent) : QWidget(parent) { setFixedSize(sizeHint()); }

void SignalBars::setLevel(int level)
{
	level = level < 0 ? -1 : std::min(level, 4);
	if (level == level_)
		return;
	level_ = level;
	update();
}

void SignalBars::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	p.setPen(Qt::NoPen);
	// 0 barras = sinal muito fraco: so a primeira acesa, em vermelho. Sem leitura: tudo apagado.
	const QColor on = level_ >= 3 ? QColor(kGreen) : (level_ == 2 ? QColor(kAmber) : QColor(kRed));
	const int heights[4] = {4, 7, 10, 13};
	for (int i = 0; i < 4; ++i) {
		const bool active = level_ > 0 ? i < level_ : (level_ == 0 && i == 0);
		p.setBrush(active ? on : QColor(kOff));
		p.drawRoundedRect(QRectF(i * 5, height() - heights[i], 3, heights[i]), 1, 1);
	}
}

BatteryGauge::BatteryGauge(QWidget *parent) : QWidget(parent) { setFixedSize(sizeHint()); }

void BatteryGauge::setValue(int percent, bool charging)
{
	percent = percent < 0 ? -1 : std::min(percent, 100);
	if (percent == percent_ && charging == charging_)
		return;
	percent_ = percent;
	charging_ = charging;
	update();
}

void BatteryGauge::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);
	const QRectF body(0.5, 2.5, 21, 9);
	p.setPen(QPen(QColor(kMuted), 1));
	p.setBrush(Qt::NoBrush);
	p.drawRoundedRect(body, 2, 2);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(kMuted));
	p.drawRect(QRectF(22, 5, 2, 4));
	if (percent_ < 0)
		return;
	p.setBrush(percent_ < 20 ? QColor(kAmber) : QColor(kGreen));
	const double w = (body.width() - 3) * percent_ / 100.0;
	if (w > 0)
		p.drawRoundedRect(QRectF(body.left() + 1.5, body.top() + 1.5, w, body.height() - 3), 1, 1);
	if (charging_) { // raio
		QPainterPath bolt;
		bolt.moveTo(12.5, 3.5);
		bolt.lineTo(8, 8);
		bolt.lineTo(11, 8);
		bolt.lineTo(9.5, 11.5);
		bolt.lineTo(14, 6.5);
		bolt.lineTo(11, 6.5);
		bolt.closeSubpath();
		p.setBrush(QColor(255, 255, 255, 235));
		p.drawPath(bolt);
	}
}

// ------------------------------------------------------------------ DeviceCard
DeviceCard::DeviceCard(const std::string &key, QWidget *parent) : QFrame(parent), key_(key)
{
	setObjectName(QStringLiteral("bdsmCard"));
	setProperty("tally", QStringLiteral("OFF"));
	auto *root = new QVBoxLayout(this);
	root->setContentsMargins(10, 8, 8, 8);
	root->setSpacing(5);

	// Linha 1: bolinha de estado, nome, selo de tally (so quando ativo) e menu
	auto *head = new QHBoxLayout;
	head->setSpacing(6);
	dot_ = new QLabel(QStringLiteral("●"), this);
	auto *nameLabel = new ElidedLabel(this);
	nameLabel->setStyleSheet(QStringLiteral("font-weight: 700; font-size: 13px;"));
	name_ = nameLabel;
	tally_ = new QLabel(this);
	tally_->setAlignment(Qt::AlignCenter);
	tally_->hide();
	more_ = new QToolButton(this);
	more_->setObjectName(QStringLiteral("more"));
	more_->setText(QStringLiteral("⋮"));
	more_->setToolTip(tr_("BdsmLink.Menu.Tip"));
	more_->setPopupMode(QToolButton::InstantPopup);
	menu_ = new QMenu(this);
	more_->setMenu(menu_);
	head->addWidget(dot_, 0);
	head->addWidget(name_, 1);
	head->addWidget(tally_, 0);
	head->addWidget(more_, 0);
	root->addLayout(head);

	// Linha 2: estado/IP a esquerda; bateria e Wi-Fi a direita
	auto *info = new QHBoxLayout;
	info->setSpacing(6);
	auto *st = new ElidedLabel(this);
	st->setObjectName(QStringLiteral("muted"));
	status_ = st;
	battery_ = new BatteryGauge(this);
	batteryText_ = new QLabel(this);
	wifi_ = new SignalBars(this);
	wifiText_ = new QLabel(this);
	batteryText_->setObjectName(QStringLiteral("muted"));
	wifiText_->setObjectName(QStringLiteral("muted"));
	info->addWidget(status_, 1);
	info->addWidget(battery_, 0);
	info->addWidget(batteryText_, 0);
	info->addSpacing(4);
	info->addWidget(wifi_, 0);
	info->addWidget(wifiText_, 0);
	root->addLayout(info);

	// Linha 3: acao principal (fonte BSP), fonte NDI (secundaria, via DistroAV) e pareamento
	auto *actions = new QHBoxLayout;
	actions->setSpacing(6);
	addBsp_ = new QPushButton(tr_("BdsmLink.AddToObs"), this);
	addBsp_->setObjectName(QStringLiteral("primary"));
	addBsp_->setCursor(Qt::PointingHandCursor);
	addNdi_ = new QPushButton(tr_("BdsmLink.AddNdiShort"), this);
	addNdi_->setCursor(Qt::PointingHandCursor);
	pair_ = new QPushButton(tr_("BdsmLink.Pair"), this);
	pair_->setCursor(Qt::PointingHandCursor);
	actions->addWidget(addBsp_, 1);
	actions->addWidget(addNdi_, 0);
	actions->addWidget(pair_, 0);
	root->addLayout(actions);

	// Linha 4 (so quando ha o que explicar): o que fazer
	hint_ = new QLabel(this);
	hint_->setObjectName(QStringLiteral("muted"));
	hint_->setWordWrap(true);
	hint_->hide();
	root->addWidget(hint_);

	connect(addBsp_, &QPushButton::clicked, this, [this] { emit addBspClicked(key_); });
	connect(addNdi_, &QPushButton::clicked, this, [this] { emit addNdiClicked(key_); });
	connect(pair_, &QPushButton::clicked, this, [this] { emit pairClicked(key_); });
	connect(menu_, &QMenu::aboutToShow, this, [this] { rebuildMenu(); });
}

void DeviceCard::rebuildMenu()
{
	menu_->clear();

	// Fonte do OBS usada pelo tally (antes era o seletor sempre visivel)
	QMenu *sub = menu_->addMenu(tr_("BdsmLink.Menu.TallySource"));
	auto addChoice = [&](const QString &label, const QString &value) {
		QAction *a = sub->addAction(label);
		a->setCheckable(true);
		a->setChecked(value == mapping_);
		connect(a, &QAction::triggered, this, [this, value] { emit mappingChanged(key_, value.toStdString()); });
	};
	addChoice(tr_("BdsmLink.NdiAuto"), QString());
	for (const QString &n : ndiNames_)
		addChoice(n, n);
	if (!mapping_.isEmpty() && !ndiNames_.contains(mapping_))
		addChoice(tr_("BdsmLink.NdiMissing").arg(mapping_), mapping_);

	// Estado do BSP (adicionar a fonte BSP e a acao principal do cartao)
	menu_->addSeparator();
	QAction *bspInfo = menu_->addAction(bspLine_);
	bspInfo->setEnabled(false);

	if (!distroav_) { // so para o botao "+ NDI": o BSP nao precisa do DistroAV
		QAction *how = menu_->addAction(tr_("BdsmLink.HowToInstallDistroAV"));
		connect(how, &QAction::triggered, this, [this] { emit howToClicked(); });
	}

	menu_->addSeparator();
	QAction *forget = menu_->addAction(tr_("BdsmLink.Menu.Forget"));
	forget->setEnabled(canForget_);
	connect(forget, &QAction::triggered, this, [this] {
		if (QMessageBox::question(this, tr_("BdsmLink.Title"), tr_("BdsmLink.Confirm.Forget").arg(displayName_)) ==
		    QMessageBox::Yes)
			emit forgetClicked(key_);
	});
	QAction *remove = menu_->addAction(tr_("BdsmLink.Menu.Remove"));
	connect(remove, &QAction::triggered, this, [this] {
		if (QMessageBox::question(this, tr_("BdsmLink.Title"), tr_("BdsmLink.Confirm.Remove").arg(displayName_)) ==
		    QMessageBox::Yes)
			emit removeClicked(key_);
	});
}

void DeviceCard::update(const Device &d, const QStringList &ndiNames, const NdiCardInfo &ndiInfo, const BspCardInfo &bsp)
{
	displayName_ = d.displayName();
	static_cast<ElidedLabel *>(name_)->setFullText(displayName_);
	name_->setToolTip(QStringLiteral("%1\n%2").arg(displayName_, QString::fromStdString(d.key)));

	// ---- tally: borda (via propriedade do estilo) e selo, somente quando ha PROGRAM/PREVIEW
	const QString tallyState = (d.tally == "PROGRAM" || d.tally == "PREVIEW") ? QString::fromStdString(d.tally)
										   : QStringLiteral("OFF");
	if (property("tally").toString() != tallyState) {
		setProperty("tally", tallyState);
		repolish(this);
	}
	if (tallyState == QLatin1String("OFF")) {
		tally_->hide();
	} else {
		const char *color = kGrey;
		QString label;
		tallyLook(d.tally, color, label);
		tally_->setText(label);
		tally_->setStyleSheet(QStringLiteral("background:%1; color:white; font-weight:700; border-radius:4px; padding:1px 6px;")
					      .arg(QLatin1String(color)));
		tally_->show();
	}

	// ---- estado em linguagem simples (o detalhe tecnico fica so no tooltip)
	const bool connected = d.status == ConnStatus::Connected;
	// BSP ou NDI no ar: "Disponivel" (o BSP sozinho basta). Sem nenhum dos dois: "NDI desligado", como antes.
	const bool videoOn = d.state && d.state->has_video_output();
	const bool paired = d.status == ConnStatus::Connected || d.status == ConnStatus::Connecting ||
			    d.status == ConnStatus::Disconnected;
	QString stateText, hintText;
	const char *tone = kGrey;
	switch (d.status) {
	case ConnStatus::Connected:
		if (videoOn) {
			stateText = tr_("BdsmLink.State.Available");
			tone = kGreen;
		} else {
			stateText = tr_("BdsmLink.State.NdiOff");
			tone = kAmber;
			hintText = tr_("BdsmLink.NdiOffHelp");
		}
		break;
	case ConnStatus::Connecting:
		stateText = tr_("BdsmLink.Status.Connecting");
		tone = kAmber;
		break;
	case ConnStatus::Pending:
		stateText = d.pairCode.isEmpty() ? tr_("BdsmLink.State.Pending")
						 : tr_("BdsmLink.State.PendingCode").arg(d.pairCode);
		tone = kAmber;
		break;
	case ConnStatus::Unpaired:
		stateText = tr_("BdsmLink.State.Unpaired");
		hintText = tr_("BdsmLink.State.UnpairedHelp");
		break;
	case ConnStatus::Error:
		stateText = tr_("BdsmLink.State.Error");
		tone = kRed;
		hintText = tr_("BdsmLink.State.OfflineHelp");
		break;
	case ConnStatus::Disconnected:
	default:
		stateText = tr_("BdsmLink.Status.Disconnected");
		hintText = tr_("BdsmLink.State.OfflineHelp");
		break;
	}
	dot_->setStyleSheet(QStringLiteral("color:%1; font-size:11px;").arg(QLatin1String(tone)));
	QString line = stateText;
	if (paired)
		line += QStringLiteral(" · ") + tr_("BdsmLink.State.Paired");
	line += QStringLiteral(" · ") + QString::fromStdString(d.key);
	static_cast<ElidedLabel *>(status_)->setFullText(line);
	status_->setToolTip(d.detail.isEmpty() ? line : line + QStringLiteral("\n") + d.detail);

	// ---- telemetria: so com o celular conectado; sem dado = "--", nunca valor antigo ou inventado
	const bool tele = connected && d.state.has_value();
	if (tele) {
		const auto &s = *d.state;
		battery_->setValue(s.battery_level, s.is_charging);
		batteryText_->setText(QStringLiteral("%1%").arg(s.battery_level));
		QString btip = tr_("BdsmLink.Battery") + QStringLiteral(": %1%").arg(s.battery_level);
		if (s.is_charging)
			btip += QStringLiteral(" (%1)").arg(tr_("BdsmLink.Charging"));
		if (s.battery_level < 20)
			btip += QStringLiteral(" - ") + tr_("BdsmLink.BatteryLow");
		battery_->setToolTip(btip);
		batteryText_->setToolTip(btip);
		batteryText_->setStyleSheet(s.battery_level < 20
						    ? QStringLiteral("color:%1; font-weight:600;").arg(QLatin1String(kAmber))
						    : QString());
		if (s.wifi_level) {
			wifi_->setLevel(*s.wifi_level);
			wifiText_->setText(wifiClass(*s.wifi_level));
			QString wtip = tr_("BdsmLink.Wifi.Tip").arg(wifiClass(*s.wifi_level));
			if (s.wifi_rssi_dbm)
				wtip += QStringLiteral(" (%1 dBm)").arg(*s.wifi_rssi_dbm);
			wifi_->setToolTip(wtip);
			wifiText_->setToolTip(wtip);
		} else {
			wifi_->setLevel(-1);
			wifiText_->setText(QStringLiteral("—"));
			wifi_->setToolTip(tr_("BdsmLink.Wifi.Unavailable"));
			wifiText_->setToolTip(tr_("BdsmLink.Wifi.Unavailable"));
		}
	} else {
		battery_->setValue(-1, false);
		batteryText_->setText(QStringLiteral("—"));
		batteryText_->setStyleSheet(QString());
		battery_->setToolTip(tr_("BdsmLink.Telemetry.Unavailable"));
		batteryText_->setToolTip(tr_("BdsmLink.Telemetry.Unavailable"));
		wifi_->setLevel(-1);
		wifiText_->setText(QStringLiteral("—"));
		wifi_->setToolTip(tr_("BdsmLink.Telemetry.Unavailable"));
		wifiText_->setToolTip(tr_("BdsmLink.Telemetry.Unavailable"));
	}

	// ---- acao principal: Adicionar ao OBS pela fonte BSP (nao depende do NDI nem do DistroAV). Mesma regra
	// do antigo item do menu: so fica desabilitada quando a fonte ja esta na cena alvo (nada a duplicar).
	const bool bspInScene = bsp.plan.action == bdsm::bsp::BspAddAction::AlreadyInScene;
	const QString bsrc = QString::fromStdString(bsp.plan.source_name);
	addBsp_->setText(bspInScene ? tr_("BdsmLink.Added") : tr_("BdsmLink.AddToObs"));
	addBsp_->setEnabled(!bspInScene);
	addBsp_->setToolTip(bspInScene ? tr_("BdsmLink.Bsp.InScene").arg(bsrc, bsp.targetScene)
				       : tr_("BdsmLink.AddBspSourceTip").arg(bsp.targetScene));

	// ---- secundaria: fonte NDI via DistroAV (o aviso do DistroAV vale so para este botao)
	const bdsm::AddPlan &plan = ndiInfo.plan;
	const QString src = QString::fromStdString(plan.source_name);
	QString ndiText = tr_("BdsmLink.AddNdiShort");
	QString ndiTip;
	bool canAddNdi = false;
	if (ndiInfo.distroav && plan.action == bdsm::AddAction::AlreadyInScene) {
		ndiText = tr_("BdsmLink.NdiAdded");
		ndiTip = tr_("BdsmLink.SourceInScene").arg(src, ndiInfo.targetScene);
	} else if (!connected) {
		ndiTip = hintText.isEmpty() ? tr_("BdsmLink.Unavailable") : hintText;
	} else if (!ndiInfo.distroav) {
		ndiTip = tr_("BdsmLink.DistroMissingHelp");
	} else if (plan.action == bdsm::AddAction::NoNdiName) {
		ndiTip = tr_("BdsmLink.NdiOffHelp");
	} else {
		canAddNdi = true; // AddExisting ou CreateNew
		ndiTip = tr_("BdsmLink.AddNdiSourceTip").arg(ndiInfo.targetScene);
	}
	addNdi_->setText(ndiText);
	addNdi_->setEnabled(canAddNdi);
	addNdi_->setToolTip(ndiTip);
	hint_->setText(hintText);
	hint_->setVisible(!hintText.isEmpty());

	// ---- pareamento (independente de adicionar fonte)
	pair_->setText(paired ? tr_("BdsmLink.Repair") : tr_("BdsmLink.Pair"));
	pair_->setEnabled(d.status != ConnStatus::Pending);
	pair_->setToolTip(paired ? tr_("BdsmLink.RepairTip") : tr_("BdsmLink.PairTip"));

	// ---- dados do menu (montado sob demanda)
	distroav_ = ndiInfo.distroav;
	canForget_ = d.status != ConnStatus::Unpaired || d.state.has_value();
	mapping_ = QString::fromStdString(d.mapping);
	ndiNames_ = ndiNames;
	switch (bsp.indicator) {
	case bdsm::bsp::BspIndicator::Receiving: {
		const BspLiveStatus &l = *bsp.live;
		bspLine_ = tr_("BdsmLink.Bsp.Receiving")
				   .arg(l.has_rtt ? QString::number(l.rtt_ms, 'f', 0) : QStringLiteral("--"))
				   .arg(l.loss_pct, 0, 'f', 1)
				   .arg(l.kbps / 1000.0, 0, 'f', 1)
				   .arg(l.width)
				   .arg(l.height);
		break;
	}
	case bdsm::bsp::BspIndicator::Waiting:
		bspLine_ = tr_("BdsmLink.Bsp.Waiting");
		break;
	case bdsm::bsp::BspIndicator::Off:
	default:
		bspLine_ = tr_("BdsmLink.Bsp.Off");
		break;
	}
}

// ------------------------------------------------------------------ BdsmDock
BdsmDock::BdsmDock(DeviceManager *mgr, QWidget *parent) : QWidget(parent), mgr_(mgr)
{
	setObjectName(QStringLiteral("bdsmDock"));
	setAttribute(Qt::WA_StyledBackground, true);
	setStyleSheet(QString::fromUtf8(kDockStyle));
	disc_ = new MdnsDiscovery(this);
	auto *root = new QVBoxLayout(this);
	root->setContentsMargins(10, 10, 10, 10);
	root->setSpacing(8);

	// Cabecalho
	auto *head = new QHBoxLayout;
	auto *titles = new QVBoxLayout;
	titles->setSpacing(0);
	auto *title = new QLabel(tr_("BdsmLink.Title"), this);
	title->setObjectName(QStringLiteral("title"));
	auto *subtitle = new QLabel(tr_("BdsmLink.Subtitle"), this);
	subtitle->setObjectName(QStringLiteral("subtitle"));
	titles->addWidget(title);
	titles->addWidget(subtitle);
	head->addLayout(titles, 1);
	onAir_ = new QLabel(this);
	onAir_->setAlignment(Qt::AlignCenter);
	onAir_->hide();
	head->addWidget(onAir_, 0, Qt::AlignTop);
	root->addLayout(head);

	// Descoberta
	auto *disc = new QHBoxLayout;
	disc->setSpacing(8);
	discoverBtn_ = new QPushButton(tr_("BdsmLink.Discover"), this);
	discoverBtn_->setCursor(Qt::PointingHandCursor);
	discoveryState_ = new QLabel(this);
	discoveryState_->setObjectName(QStringLiteral("muted"));
	discoveryState_->setWordWrap(true);
	ipToggle_ = new QPushButton(tr_("BdsmLink.AddByIp"), this);
	ipToggle_->setCheckable(true);
	ipToggle_->setCursor(Qt::PointingHandCursor);
	disc->addWidget(discoverBtn_, 0);
	disc->addWidget(discoveryState_, 1);
	disc->addWidget(ipToggle_, 0);
	root->addLayout(disc);

	// Adicionar por IP (recolhido por padrao)
	addRow_ = new QWidget(this);
	auto *addLay = new QHBoxLayout(addRow_);
	addLay->setContentsMargins(0, 0, 0, 0);
	addEdit_ = new QLineEdit(addRow_);
	addEdit_->setPlaceholderText(tr_("BdsmLink.AddPlaceholder"));
	addBtn_ = new QPushButton(tr_("BdsmLink.Add"), addRow_);
	addLay->addWidget(addEdit_, 1);
	addLay->addWidget(addBtn_, 0);
	addRow_->hide();
	root->addWidget(addRow_);

	message_ = new QLabel(this);
	message_->setWordWrap(true);
	message_->hide();
	root->addWidget(message_);

	scroll_ = new QScrollArea(this);
	scroll_->setWidgetResizable(true);
	scroll_->setFrameShape(QFrame::NoFrame);
	scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	listHost_ = new QWidget;
	listLayout_ = new QVBoxLayout(listHost_);
	listLayout_->setContentsMargins(0, 0, 0, 0);
	listLayout_->setSpacing(8);
	empty_ = new QLabel(tr_("BdsmLink.NoDevices"), listHost_);
	empty_->setObjectName(QStringLiteral("muted"));
	empty_->setWordWrap(true);
	empty_->setAlignment(Qt::AlignCenter);
	listLayout_->addWidget(empty_);
	listLayout_->addStretch(1);
	scroll_->setWidget(listHost_);
	root->addWidget(scroll_, 1);

	refreshTimer_.setSingleShot(true);
	refreshTimer_.setInterval(120);
	periodic_.setInterval(3000);
	messageTimer_.setSingleShot(true);
	messageTimer_.setInterval(15000);

	connect(&refreshTimer_, &QTimer::timeout, this, &BdsmDock::refresh);
	connect(&periodic_, &QTimer::timeout, this, &BdsmDock::scheduleRefresh);
	connect(&messageTimer_, &QTimer::timeout, message_, &QLabel::hide);
	connect(addBtn_, &QPushButton::clicked, this, &BdsmDock::onAdd);
	connect(addEdit_, &QLineEdit::returnPressed, this, &BdsmDock::onAdd);
	connect(ipToggle_, &QPushButton::toggled, addRow_, &QWidget::setVisible);
	connect(discoverBtn_, &QPushButton::clicked, this, &BdsmDock::onDiscover);
	connect(disc_, &MdnsDiscovery::finished, this, &BdsmDock::onDiscoveryFinished);
	if (BspManager *bm = BspManager::instance())
		connect(bm, &BspManager::changed, this, &BdsmDock::scheduleRefresh);
	if (mgr_) {
		connect(mgr_, &DeviceManager::changed, this, &BdsmDock::scheduleRefresh);
		connect(mgr_, &DeviceManager::notice, this, &BdsmDock::onNotice);
	}
	periodic_.start();
	refresh();
}

BdsmDock::~BdsmDock() = default;

void BdsmDock::scheduleRefresh()
{
	if (!refreshTimer_.isActive())
		refreshTimer_.start();
}

void BdsmDock::showMessage(const QString &text, bool error)
{
	message_->setStyleSheet(error ? QStringLiteral("color:%1; font-weight:600;").arg(QLatin1String(kRed))
				      : QStringLiteral("color:%1;").arg(QLatin1String(kMuted)));
	message_->setText(text);
	message_->show();
	messageTimer_.start();
}

void BdsmDock::onNotice(const QString &message, bool warning) { showMessage(message, warning); }

void BdsmDock::updateDiscoveryLabel()
{
	QString text;
	const char *color = kMuted;
	if (disc_->running()) {
		text = tr_("BdsmLink.Discovering");
	} else if (discoverFailed_) {
		text = tr_("BdsmLink.DiscoverFailed");
		color = kRed;
	} else if (deviceCount_ == 0) {
		text = tr_("BdsmLink.NoneFound");
	} else if (deviceCount_ == 1) {
		text = tr_("BdsmLink.Found1");
	} else {
		text = tr_("BdsmLink.FoundN").arg(deviceCount_);
	}
	discoveryState_->setStyleSheet(QStringLiteral("color:%1;").arg(QLatin1String(color)));
	discoveryState_->setText(text);
}

void BdsmDock::onAdd()
{
	if (!mgr_)
		return;
	QString err;
	if (mgr_->addDevice(addEdit_->text().trimmed(), &err)) {
		addEdit_->clear();
	} else {
		showMessage(tr_("BdsmLink.InvalidAddress") + ": " + addEdit_->text(), true);
	}
}

void BdsmDock::onDiscover()
{
	if (disc_->running())
		return;
	discoverBtn_->setEnabled(false);
	discoverFailed_ = false;
	disc_->start();
	updateDiscoveryLabel();
}

void BdsmDock::onDiscoveryFinished(const std::vector<bdsm::MdnsEndpoint> &found)
{
	discoverBtn_->setEnabled(true);
	discoverFailed_ = disc_->failed();
	if (mgr_) {
		int added = 0;
		for (const auto &e : found) {
			std::string key = e.ip + ":" + std::to_string(e.port);
			if (!mgr_->device(key)) {
				mgr_->addDevice(QString::fromStdString(key));
				++added;
			}
		}
		if (added > 0)
			showMessage(tr_("BdsmLink.DiscoverResult").arg(added), false);
	}
	refresh();
}

void BdsmDock::refresh()
{
	if (!mgr_) {
		deviceCount_ = connectedCount_ = 0;
		updateDiscoveryLabel();
		return;
	}
	QStringList ndiNames;
	ObsNdiScan scan;
	try {
		scan = scan_ndi();
		for (const auto &s : scan.sources)
			ndiNames << QString::fromStdString(s.name);
		ndiNames.sort();
		ndiNames.removeDuplicates();
	} catch (...) {
	}

	ObsBspScan bspScan;
	try {
		bspScan = scan_bsp();
		for (const auto &s : bspScan.sources) // as fontes BSP tambem servem de mapeamento do tally
			ndiNames << QString::fromStdString(s.name);
		ndiNames.sort();
		ndiNames.removeDuplicates();
	} catch (...) {
	}

	auto devs = mgr_->devices();
	// remove cartoes de celulares que sumiram
	for (auto it = cards_.begin(); it != cards_.end();) {
		bool still = std::any_of(devs.begin(), devs.end(), [&](const Device *d) { return d->key == it->first; });
		if (!still) {
			it->second->deleteLater();
			it = cards_.erase(it);
		} else {
			++it;
		}
	}
	// cria os novos e atualiza todos, na ordem da lista
	int pos = 0;
	for (const Device *d : devs) {
		DeviceCard *card;
		auto it = cards_.find(d->key);
		if (it == cards_.end()) {
			card = new DeviceCard(d->key, listHost_);
			cards_[d->key] = card;
			connect(card, &DeviceCard::pairClicked, this, [this](const std::string &k) {
				if (mgr_)
					mgr_->pair(k);
			});
			connect(card, &DeviceCard::forgetClicked, this, [this](const std::string &k) {
				if (mgr_)
					mgr_->forget(k);
			});
			connect(card, &DeviceCard::removeClicked, this, [this](const std::string &k) {
				if (mgr_)
					mgr_->removeDevice(k);
			});
			connect(card, &DeviceCard::addNdiClicked, this, [this](const std::string &k) { onAddNdi(k); });
			connect(card, &DeviceCard::addBspClicked, this, [this](const std::string &k) { onAddBsp(k); });
			connect(card, &DeviceCard::howToClicked, this,
				[] { QDesktopServices::openUrl(QUrl(QString::fromLatin1(kHowToInstallUrl))); });
			connect(card, &DeviceCard::mappingChanged, this, [this](const std::string &k, const std::string &s) {
				if (mgr_)
					mgr_->setMapping(k, s);
			});
		} else {
			card = it->second;
		}
		if (listLayout_->indexOf(card) != pos)
			listLayout_->insertWidget(pos, card);
		NdiCardInfo ni;
		ni.distroav = scan.distroav;
		ni.targetScene = QString::fromStdString(scan.target_scene);
		ni.plan = bdsm::plan_add_ndi_source(d->displayName().toStdString(), d->ndiStreamName(), scan.target_scene,
						    scan.sources, scan.taken_names);
		BspCardInfo bi;
		const std::string bspName = d->state ? d->state->device_name : std::string();
		if (BspManager *bm = BspManager::instance())
			bi.live = bm->statusFor(d->ep.host, bspName);
		bi.indicator = bdsm::bsp::bsp_indicator(bi.live.has_value(),
							bi.live ? bi.live->state : bdsm::bsp::SessionState::Idle);
		bi.targetScene = QString::fromStdString(bspScan.target_scene);
		bi.plan = bdsm::bsp::plan_add_bsp_source(bspName, d->ep.host, bspScan.target_scene, bspScan.sources,
							 bspScan.taken_names);
		card->update(*d, ndiNames, ni, bi);
		++pos;
	}
	empty_->setVisible(devs.empty());
	deviceCount_ = (int)devs.size();
	connectedCount_ = mgr_->connectedCount();
	updateDiscoveryLabel();

	// Indicador global: so aparece quando ha celular NO AR (texto + cor).
	int onAir = mgr_->onAirCount();
	if (onAir == 0) {
		onAir_->hide();
	} else {
		onAir_->setText(onAir == 1 ? tr_("BdsmLink.OnAirOne") : tr_("BdsmLink.OnAirMany").arg(onAir));
		onAir_->setStyleSheet(QStringLiteral("background:%1; color:white; font-weight:700; border-radius:4px; padding:2px 8px;")
					      .arg(QLatin1String(kRed)));
		onAir_->show();
	}
}

void BdsmDock::onAddBsp(const std::string &key)
{
	if (!mgr_)
		return;
	const Device *d = mgr_->device(key);
	if (!d)
		return;
	BspAddOutcome o;
	try {
		o = add_bsp_source_for(d->state ? d->state->device_name : std::string(), d->ep.host, d->key);
	} catch (const std::exception &e) { // nunca derrubar o OBS
		showMessage(QString::fromUtf8(e.what()), true);
		return;
	}
	if (!o.ok) {
		showMessage(tr_(o.error_key.c_str()), true);
		return;
	}
	const QString src = QString::fromStdString(o.source_name);
	const QString scene = QString::fromStdString(o.target_scene);
	// Sem mapeamento manual de tally ainda: aponta para esta fonte (o tally usa o nome da fonte do OBS).
	// A fonte criada agora ja casa sozinha pela `link_key` (core/tally.hpp); o mapeamento continua para a
	// fonte REAPROVEITADA sem chave quando o app do celular e antigo (sem bspStreamName).
	if (d->mapping.empty())
		mgr_->setMapping(key, o.source_name);
	switch (o.action) {
	case bdsm::bsp::BspAddAction::CreateNew:
		showMessage(tr_("BdsmLink.Bsp.Added").arg(src, scene), false);
		break;
	case bdsm::bsp::BspAddAction::AddExisting:
		showMessage(tr_("BdsmLink.Bsp.AddedExisting").arg(src, scene), false);
		break;
	default:
		showMessage(tr_("BdsmLink.Bsp.AlreadyThere").arg(src, scene), false);
		break;
	}
	scheduleRefresh();
}

void BdsmDock::onAddNdi(const std::string &key)
{
	if (!mgr_)
		return;
	const Device *d = mgr_->device(key);
	if (!d)
		return;
	AddOutcome o;
	try {
		o = add_ndi_source_for(d->displayName().toStdString(), d->ndiStreamName());
	} catch (const std::exception &e) { // nunca derrubar o OBS
		showMessage(QString::fromUtf8(e.what()), true);
		return;
	}
	if (!o.ok) {
		showMessage(tr_(o.error_key.c_str()), true);
		return;
	}
	const QString src = QString::fromStdString(o.source_name);
	const QString scene = QString::fromStdString(o.target_scene);
	// Registra o mapeamento dispositivo -> fonte do OBS (usado pelo tally).
	mgr_->setMapping(key, o.source_name);
	switch (o.action) {
	case bdsm::AddAction::CreateNew:
		showMessage(tr_("BdsmLink.Added").arg(src, scene), false);
		break;
	case bdsm::AddAction::AddExisting:
		showMessage(tr_("BdsmLink.AddedExisting").arg(src, scene), false);
		break;
	default:
		showMessage(tr_("BdsmLink.AlreadyThere").arg(src, scene), false);
		break;
	}
	scheduleRefresh();
}

} // namespace bdsm_qt

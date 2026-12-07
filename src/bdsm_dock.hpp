// Dock do OBS (View > Docks > "BDSM Link"): lista compacta dos celulares BDSM com estado, bateria,
// sinal Wi-Fi, a acao principal "Adicionar ao OBS" (fonte BSP, sem depender do NDI nem do DistroAV),
// a secundaria "+ NDI" (fonte NDI via DistroAV) e o pareamento. O resto (fonte do tally, estado do BSP,
// como instalar o DistroAV, esquecer, remover) fica no menu de cada linha. Detalhes tecnicos nao
// aparecem na lista.
#pragma once

#include <QFrame>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QWidget>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "bsp_link.hpp"
#include "bsp_manager.hpp"
#include "mdns.hpp"
#include "ndi_link.hpp"

class QLabel;
class QLineEdit;
class QMenu;
class QPushButton;
class QScrollArea;
class QToolButton;
class QVBoxLayout;

namespace bdsm_qt {

class DeviceManager;
class MdnsDiscovery;
struct Device;

// Texto localizado (locale/*.ini) -> QString. Chaves "BdsmLink.*".
QString tr_(const char *key);

// O que o cartao mostra sobre a integracao com o DistroAV (calculado pelo dock a cada atualizacao).
struct NdiCardInfo {
	bool distroav = false; // `ndi_source` registrado no OBS
	QString targetScene;   // cena que receberia a fonte
	bdsm::AddPlan plan;    // decisao pura: criar / reutilizar / ja esta na cena / NDI desligado
};

// O que o cartao mostra sobre o BSP (calculado pelo dock a cada atualizacao).
struct BspCardInfo {
	bdsm::bsp::BspIndicator indicator = bdsm::bsp::BspIndicator::Off;
	std::optional<BspLiveStatus> live; // sessao BSP deste celular (se houver fonte)
	QString targetScene;               // cena que receberia a fonte
	bdsm::bsp::BspAddPlan plan;        // criar / reutilizar / ja esta na cena
};

// Barras de sinal Wi-Fi (0..4). `level < 0` = sem leitura (desenha tudo apagado).
class SignalBars : public QWidget {
public:
	explicit SignalBars(QWidget *parent = nullptr);
	void setLevel(int level);
	QSize sizeHint() const override { return QSize(18, 14); }

protected:
	void paintEvent(QPaintEvent *) override;

private:
	int level_ = -1;
};

// Icone de bateria com preenchimento proporcional. `percent < 0` = sem leitura.
class BatteryGauge : public QWidget {
public:
	explicit BatteryGauge(QWidget *parent = nullptr);
	void setValue(int percent, bool charging);
	QSize sizeHint() const override { return QSize(26, 14); }

protected:
	void paintEvent(QPaintEvent *) override;

private:
	int percent_ = -1;
	bool charging_ = false;
};

// Cartao compacto de UM celular.
class DeviceCard : public QFrame {
	Q_OBJECT
public:
	explicit DeviceCard(const std::string &key, QWidget *parent = nullptr);
	void update(const Device &d, const QStringList &ndiNames, const NdiCardInfo &ndi, const BspCardInfo &bsp);

signals:
	void pairClicked(const std::string &key);
	void forgetClicked(const std::string &key);
	void removeClicked(const std::string &key);
	void mappingChanged(const std::string &key, const std::string &source);
	void addNdiClicked(const std::string &key);
	void addBspClicked(const std::string &key);
	void howToClicked();

private:
	void rebuildMenu();

	std::string key_;
	QLabel *dot_, *name_, *tally_, *status_, *batteryText_, *wifiText_, *hint_;
	BatteryGauge *battery_;
	SignalBars *wifi_;
	QPushButton *addBsp_, *addNdi_, *pair_;
	QToolButton *more_;
	QMenu *menu_;

	// Dados da ultima atualizacao, usados para montar o menu sob demanda.
	QString displayName_;
	QStringList ndiNames_;
	QString mapping_;
	bool distroav_ = true;
	bool canForget_ = false;
	QString bspLine_;
	QString lastSig_;
};

class BdsmDock : public QWidget {
	Q_OBJECT
public:
	explicit BdsmDock(DeviceManager *mgr, QWidget *parent = nullptr);
	~BdsmDock() override;

public slots:
	void scheduleRefresh();

private slots:
	void refresh();
	void onAdd();
	void onDiscover();
	void onDiscoveryFinished(const std::vector<bdsm::MdnsEndpoint> &found);
	void onNotice(const QString &message, bool warning);

private:
	void showMessage(const QString &text, bool error);
	void updateDiscoveryLabel();
	void onAddNdi(const std::string &key);
	void onAddBsp(const std::string &key);

	QPointer<DeviceManager> mgr_;
	MdnsDiscovery *disc_;
	QLineEdit *addEdit_;
	QWidget *addRow_;
	QPushButton *addBtn_, *discoverBtn_, *ipToggle_;
	QLabel *discoveryState_, *onAir_, *message_, *empty_;
	QScrollArea *scroll_;
	QWidget *listHost_;
	QVBoxLayout *listLayout_;
	std::map<std::string, DeviceCard *> cards_;
	QTimer refreshTimer_;  // coalesce atualizacoes
	QTimer periodic_;      // relista as fontes NDI do OBS (podem surgir depois)
	QTimer messageTimer_;
	bool discoverFailed_ = false;
	int deviceCount_ = 0;
	int connectedCount_ = 0;
};

} // namespace bdsm_qt

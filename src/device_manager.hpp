// Gerencia a lista de celulares BDSM: persistencia (SettingsStore), uma
// LinkConnection por celular, telemetria atual, alerta de bateria e tally.
// Thread principal (Qt). Sem acesso a API do OBS (o tally calculado chega por
// applyTally()).
#pragma once

#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QStringList>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "link_connection.hpp"
#include "link_state.hpp"
#include "link_types.hpp"
#include "secret_store.hpp"
#include "tally.hpp"
#include "util.hpp"

namespace bdsm_qt {

struct Device {
	std::string key;
	bdsm::Endpoint ep;
	std::string mapping;       // fonte do OBS (BSP ou NDI) escolhida manualmente para o tally ("" = automatico)
	ConnStatus status = ConnStatus::Disconnected;
	QString detail;
	QString pairCode;
	std::optional<bdsm::LinkState> state;
	std::string tally = "OFF"; // ultimo tally calculado/enviado
	bdsm::BatteryAlert battery;
	LinkConnection *conn = nullptr;

	QString displayName() const;
	std::optional<std::string> ndiStreamName() const { return state ? state->ndi_stream_name : std::nullopt; }
	// Nome da fonte BSP com o BSP do celular no ar (LinkState.bspStreamName); nullopt = desligado/app antigo.
	std::optional<std::string> bspStreamName() const { return state ? state->bsp_stream_name : std::nullopt; }
};

// Credenciais do pareamento do Link reaproveitadas pelo BSP (secao 4.1: HELLO com prova HMAC do token).
// O token NUNCA e logado nem exibido; quem usar deve apagar a copia assim que derivar o Kt.
struct BspCredentials {
	std::string token;
	std::string client_id;   // "obs-<uuid>": o mesmo do pareamento (a fonte localiza o cliente por ele)
	std::string client_name; // "OBS Studio (PC)"
};

class DeviceManager : public QObject {
	Q_OBJECT
public:
	// `configDir` em UTF-8 (obs_module_config_path); `hostName` para o nome do cliente.
	DeviceManager(const std::string &configDir, const QString &hostName, QObject *parent = nullptr);
	~DeviceManager() override;

	// Cria as conexoes dos celulares salvos.
	void load();
	// Encerra tudo (sockets, timers). Idempotente. Usado em OBS_FRONTEND_EVENT_EXIT.
	void shutdown();

	// Dispositivos na ordem de insercao.
	std::vector<const Device *> devices() const;
	const Device *device(const std::string &key) const;
	int connectedCount() const;
	// Celulares conectados cujo tally e PROGRAM ("no ar").
	int onAirCount() const;

	// "IP[:porta]". Devolve false se o texto for invalido.
	bool addDevice(const QString &text, QString *error = nullptr);
	void removeDevice(const std::string &key);
	void pair(const std::string &key);
	void forget(const std::string &key);
	void setMapping(const std::string &key, const std::string &sourceName);

	// Alvos do calculo de tally e resultado.
	std::vector<bdsm::TallyTarget> tallyTargets() const;
	void applyTally(const std::map<std::string, std::string> &computed);

	bool autoRepair() const { return autoRepair_; }

	// Token do celular pareado para o BSP: casa pelo IP (preferindo a porta do Link `link_port`, se
	// conhecida); se nao achar, pela chave do Link gravada na fonte (`linkKey`, vale mesmo com o IP
	// novo e o celular fora do Link) e, por fim, pelo nome do aparelho. nullopt = nao pareado. Thread da UI.
	std::optional<BspCredentials> bspCredentials(const std::string &host, int linkPort, const std::string &deviceName,
						     const std::string &linkKey = {}) const;

signals:
	void changed();                                  // algo mudou na lista/estado (coalescido pela UI)
	void tallyInputsChanged();                       // ndiStreamName/bspStreamName/mapeamento mudou: recalcular tally
	void notice(const QString &message, bool warning); // alerta (bateria baixa, revogado...)
	void logMessage(const QString &message);

private:
	Device *find(const std::string &key);
	void createDevice(const std::string &key, const bdsm::Endpoint &ep);
	void onStatus(const std::string &key, int status, const QString &detail);
	void onState(const std::string &key, const bdsm::LinkState &st);

	std::unique_ptr<bdsm::SettingsStore> store_;
	QString clientName_;
	QNetworkAccessManager nam_;
	std::vector<std::string> order_;
	std::map<std::string, std::unique_ptr<Device>> devices_;
	bool autoRepair_ = true;
	bool down_ = false;
};

} // namespace bdsm_qt

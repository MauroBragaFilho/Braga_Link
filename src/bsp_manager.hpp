// Gerenciador do BSP no plugin: dono do navegador mDNS, do registro das sessoes ativas (uma por fonte
// "BDSM (BSP)" do OBS) e do acesso as credenciais do Link (DeviceManager). Thread da UI do Qt, EXCETO
// instance()/isShutdown(), que sao seguras de qualquer thread. Criado em obs_module_load; o
// DeviceManager e ligado depois (obs_module_post_load).
#pragma once

#include <QObject>
#include <QString>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "bsp_browser.hpp"
#include "bsp_media_worker.hpp"
#include "bsp_session.hpp"

namespace bdsm_qt {

class DeviceManager;
class BspSession;

// Texto localizado (locale/*.ini). Chaves "BspSource.*" / "BdsmLink.Bsp.*".
QString bsp_text(const char *key);
// Escreve no log do OBS com o prefixo do plugin (nunca recebe token, chave ou IP completo do receptor).
void bsp_log(const QString &msg);

// Configuracao da fonte do OBS (propriedades).
struct BspConfig {
	std::string device_name; // celular escolhido na lista ("BDSM (Scorpio)")
	std::string manual;      // "IP[:porta]" manual (tem prioridade)
	std::string last_host;   // ultimo IP conhecido (gravado pelo dock ao criar a fonte)
	std::string link_key;    // chave do celular no Link ("host:porta"); vazia se `device` foi trocado
	int preset = 1;          // 0 baixa latencia, 1 equilibrado, 2 estavel

	bool same_target(const BspConfig &o) const
	{
		return device_name == o.device_name && manual == o.manual && last_host == o.last_host &&
		       link_key == o.link_key;
	}
};

// Estado de uma sessao para o dock e para as propriedades da fonte.
struct BspLiveStatus {
	bdsm::bsp::SessionState state = bdsm::bsp::SessionState::Idle;
	bdsm::bsp::SessionError error = bdsm::bsp::SessionError::None;
	std::string device_name; // configurado
	std::string host;        // celular resolvido (so para casar com o dock; nao e exibido)
	bool has_rtt = false;
	double rtt_ms = 0;
	double loss_pct = 0;
	uint32_t kbps = 0;
	uint32_t fps = 0;
	int width = 0, height = 0;
	double delay_ms = 0;
	bool aead = false;
	bool paused = false;
	int64_t reconnect_in_ms = 0;
	int battery = -1; // META (-1 = desconhecida)
};

class BspManager : public QObject {
	Q_OBJECT
public:
	explicit BspManager(QObject *parent = nullptr);
	~BspManager() override;

	// Instancia global (nullptr antes de criar/depois de destruir). Qualquer thread.
	static BspManager *instance();
	static bool alive() { return instance() != nullptr; }

	void attachDevices(DeviceManager *dm) { devices_ = dm; }
	DeviceManager *devices() const { return devices_; }
	BspBrowser *browser() { return &browser_; }

	// Para e junta todas as sessoes (threads de midia, sockets). Idempotente. Thread da UI.
	void shutdown();
	bool isShutdown() const { return down_; }

	// Cria e inicia uma sessao para uma fonte do OBS. Thread da UI. nullptr se ja encerrado.
	BspSession *createSession(IBspSink *sink, const BspConfig &cfg);
	// Encerra e apaga a sessao de forma SINCRONA (junta a thread de midia). Thread da UI.
	void destroySession(BspSession *s);

	std::vector<BspLiveStatus> liveStatuses() const;
	// Sessao que corresponde ao celular (por IP resolvido ou por nome do aparelho).
	std::optional<BspLiveStatus> statusFor(const std::string &host, const std::string &deviceName) const;
	size_t sessionCount() const { return sessions_.size(); }

signals:
	void changed(); // algum estado de sessao mudou (o dock atualiza)

private:
	friend class BspSession;
	void notifyChanged() { emit changed(); }

	DeviceManager *devices_ = nullptr;
	BspBrowser browser_;
	std::vector<BspSession *> sessions_;
	bool down_ = false;
};

} // namespace bdsm_qt

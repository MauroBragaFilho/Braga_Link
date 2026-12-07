// Descoberta mDNS dos celulares BSP (`_bsp._tcp`, secao 3 da especificacao) com QUdpSocket.
// Como o MdnsDiscovery do Link (que busca `_bdsm._tcp`), envia a consulta PTR de uma porta efemera com
// o bit "unicast-response"; ALEM disso escuta o grupo multicast 224.0.0.251:5353 (porta compartilhada com
// o servico mDNS do Windows) para ouvir anuncios e respostas multicast. O pacote e o parser vivem em
// core/mdns.* e core/bsp_link.*. Thread da UI; so roda enquanto alguem precisa (acquire/kick).
#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "bsp_link.hpp"

class QUdpSocket;

namespace bdsm_qt {

class BspBrowser : public QObject {
	Q_OBJECT
public:
	explicit BspBrowser(QObject *parent = nullptr);
	~BspBrowser() override;

	// Contagem de interessados: roda (consulta a cada 5 s) enquanto >= 1.
	void acquire();
	void release();
	// Rajada curta de consultas (ex.: o usuario abriu as propriedades da fonte).
	void kick();
	void shutdown();

	// Celulares vistos nos ultimos 45 s, ordenados por nome.
	std::vector<bdsm::bsp::BspEndpoint> endpoints() const;
	// Casa pelo nome (bdsm::bsp::match_device_name: "BDSM (Scorpio)" == "Scorpio" == "BDSM (Scorpio) (2)";
	// "samsung SM-X" == "SM-X" se for o unico). Empate: prefere o anuncio em `preferredHost`.
	std::optional<bdsm::bsp::BspEndpoint> findByName(const std::string &name, const std::string &preferredHost = {}) const;
	// Anuncio BSP do celular nesse IP (a porta real do controle, que pode nao ser 7070).
	std::optional<bdsm::bsp::BspEndpoint> findByHost(const std::string &host) const;

signals:
	void changed();

private:
	void startSockets();
	void stopSockets();
	void sendQuery();
	void onReadyRead(QUdpSocket *s);
	void expire();

	struct Entry {
		bdsm::bsp::BspEndpoint ep;
		qint64 seenMs = 0;
	};

	QUdpSocket *query_ = nullptr;  // porta efemera (envia consultas, recebe respostas unicast)
	QUdpSocket *listen_ = nullptr; // 5353 compartilhada (opcional)
	QTimer periodic_;
	QTimer burst_;
	QElapsedTimer clock_;
	int refs_ = 0;
	int burstLeft_ = 0;
	std::map<std::string, Entry> cache_;
};

} // namespace bdsm_qt

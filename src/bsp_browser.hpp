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
	// Casa por nome normalizado ("BDSM (Scorpio)" == "Scorpio").
	std::optional<bdsm::bsp::BspEndpoint> findByName(const std::string &name) const;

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

#include "bdsm-link-dock.hpp"
#include <QStyle>
#include <QFont>
#include <QHBoxLayout>

BdsmLinkDock::BdsmLinkDock(QWidget *parent) : QWidget(parent) {
    auto *layout = new QVBoxLayout(this);
    
    // Conexão manual / Fallback se o mDNS falhar
    auto *connLayout = new QHBoxLayout();
    ipInput = new QLineEdit("bdsm.local", this);
    ipInput->setPlaceholderText("IP ou hostname (ex: bdsm.local)");
    connectBtn = new QPushButton("Conectar", this);
    connLayout->addWidget(ipInput);
    connLayout->addWidget(connectBtn);
    layout->addLayout(connLayout);

    statusLabel = new QLabel("Desconectado", this);
    statusLabel->setStyleSheet("color: #ff9900; font-weight: bold;");
    
    batteryLabel = new QLabel("Bateria: --%", this);
    sourceLabel = new QLabel("Fonte: --", this);
    fpsLabel = new QLabel("FPS: --", this);
    micLabel = new QLabel("Mic: --", this);
    
    layout->addWidget(statusLabel);
    layout->addWidget(batteryLabel);
    layout->addWidget(sourceLabel);
    layout->addWidget(fpsLabel);
    layout->addWidget(micLabel);
    layout->addStretch();
    
    setLayout(layout);

    webSocket = new QWebSocket();
    connect(connectBtn, &QPushButton::clicked, this, &BdsmLinkDock::onConnectClicked);
    connect(webSocket, &QWebSocket::connected, this, &BdsmLinkDock::onConnected);
    connect(webSocket, &QWebSocket::disconnected, this, &BdsmLinkDock::onDisconnected);
    connect(webSocket, &QWebSocket::textMessageReceived, this, &BdsmLinkDock::onTextMessageReceived);
}

BdsmLinkDock::~BdsmLinkDock() {
    if (webSocket) {
        webSocket->close();
        delete webSocket;
    }
}

void BdsmLinkDock::onConnectClicked() {
    statusLabel->setText("Conectando...");
    statusLabel->setStyleSheet("color: #ffff00; font-weight: bold;");
    
    QString host = ipInput->text();
    if(host.isEmpty()) host = "bdsm.local";
    
    QUrl url(QString("ws://%1:8080/ws/link").arg(host));
    webSocket->open(url);
}

void BdsmLinkDock::onConnected() {
    statusLabel->setText("Conectado");
    statusLabel->setStyleSheet("color: #00ff00; font-weight: bold;");
}

void BdsmLinkDock::onDisconnected() {
    statusLabel->setText("Desconectado");
    statusLabel->setStyleSheet("color: #ff0000; font-weight: bold;");
}

void BdsmLinkDock::onTextMessageReceived(QString message) {
    QJsonDocument doc = QJsonDocument::fromJson(message.toUtf8());
    if(!doc.isNull() && doc.isObject()) {
        QJsonObject obj = doc.object();
        int battery = obj["batteryLevel"].toInt();
        bool charging = obj["isCharging"].toBool();
        QString source = obj["captureSource"].toString();
        int fps = obj["fps"].toInt();
        QString mic = obj["microphone"].toString();
        QString lens = obj["cameraLens"].toString();
        
        updateData(battery, charging, source, fps, mic, lens);
    }
}

void BdsmLinkDock::updateData(int battery, bool charging, const QString& source, int fps, const QString& mic, const QString& lens) {
    batteryLabel->setText(QString("Bateria: %1% %2").arg(battery).arg(charging ? "(Carregando)" : ""));
    sourceLabel->setText(QString("Fonte: %1 (%2)").arg(source).arg(lens));
    fpsLabel->setText(QString("FPS: %1").arg(fps));
    micLabel->setText(QString("Mic: %1").arg(mic));
}

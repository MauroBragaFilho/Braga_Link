#pragma once

#include <QWidget>
#include <QLabel>
#include <QVBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QWebSocket>
#include <QJsonDocument>
#include <QJsonObject>

class BdsmLinkDock : public QWidget {
    Q_OBJECT

public:
    explicit BdsmLinkDock(QWidget *parent = nullptr);
    ~BdsmLinkDock();

private slots:
    void onConnectClicked();
    void onConnected();
    void onDisconnected();
    void onTextMessageReceived(QString message);

private:
    void updateData(int battery, bool charging, const QString& source, int fps, const QString& mic, const QString& lens);

    QLineEdit* ipInput;
    QPushButton* connectBtn;
    QLabel* statusLabel;
    QLabel* batteryLabel;
    QLabel* sourceLabel;
    QLabel* fpsLabel;
    QLabel* micLabel;
    
    QWebSocket* webSocket;
};

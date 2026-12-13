#ifndef PORTALWEBSERVER_H
#define PORTALWEBSERVER_H
#include <QObject>
#include <QString>
#include <QTcpServer>
class QTcpSocket;
class QTimer;
class PortalData;
// 网页版服务门户：工具箱自己起的那个（默认 8088） 为什么要有它：原来这台机器上的门户是 nginx pod 里的一堆静态文件。
class PortalWebServer : public QObject
{
    Q_OBJECT
public:
    explicit PortalWebServer(PortalData *data, QObject *parent = nullptr);
    // 返回是否绑定成功；失败原因见 lastError()，之后会自动重试。
    bool start(quint16 port);
    void stop();
    bool isListening() const { return m_server.isListening(); }
    quint16 port() const { return m_port; }
    QString url() const;
    QString lastError() const { return m_lastError; }
    int servedRequests() const { return m_served; }
    QString lastRequestAt() const { return m_lastRequestAt; }
signals:
    // 网页版改了卡片顺序（已写进 portal.toml）—— 桌面页据此重排。
    void orderChanged();
private:
    void onNewConnection();
    void handleRequest(QTcpSocket *sock, const QByteArray &head);
    void respond(QTcpSocket *sock, int code, const QByteArray &type, const QByteArray &body);
    void ensureFresh();
    QByteArray indexHtml();
    QByteArray stateJson();
    PortalData *m_data = nullptr;
    QTcpServer m_server;
    QTimer *m_retry = nullptr;
    quint16 m_port = 8088;
    QString m_lastError;
    int m_served = 0;
    int m_pwFails = 0;
    qint64 m_pwFirstFailMs = 0;
    QString m_lastRequestAt;
    qint64 m_lastRefreshMs = 0;
};
#endif // PORTALWEBSERVER_H

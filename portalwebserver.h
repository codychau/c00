#ifndef PORTALWEBSERVER_H
#define PORTALWEBSERVER_H

#include <QObject>
#include <QString>
#include <QTcpServer>

class QTcpSocket;
class QTimer;
class PortalData;

// ─────────────────────────────────────────────────────────────
//  网页版服务门户：工具箱自己起的那个（默认 8088）
//
//  为什么要有它：原来这台机器上的门户是 nginx pod 里的一堆静态文件，改一处
//  要动 HTML；而桌面页已经把"本机有哪些服务"算清了，再让浏览器看另一份抄
//  出来的清单，两边迟早对不上。所以网页版直接复用桌面页的数据层
//  （PortalData），只多一层 HTTP。
//
//  只读：GET / + GET /api/state + /healthz，不发命令、不改任何服务。
//  端口被占（比如 nginx 门户还在跑）不当致命错误：记下原因，每 5 秒重试，
//  对方一停就自动接管 —— 用户不必重启工具箱。
// ─────────────────────────────────────────────────────────────
class PortalWebServer : public QObject
{
    Q_OBJECT
public:
    explicit PortalWebServer(PortalData *data, QObject *parent = nullptr);

    // 返回是否绑定成功；失败原因见 lastError()，之后会自动重试
    bool start(quint16 port);
    void stop();

    bool isListening() const { return m_server.isListening(); }
    quint16 port() const { return m_port; }
    QString url() const;                 // http://<本机IP>:<port>（没起来也给，便于复制）
    QString lastError() const { return m_lastError; }
    int servedRequests() const { return m_served; }
    QString lastRequestAt() const { return m_lastRequestAt; }

signals:
    // 网页版改了卡片顺序（已写进 portal.toml）—— 桌面页据此重排
    void orderChanged();

private:
    void onNewConnection();
    void handleRequest(QTcpSocket *sock, const QByteArray &head);
    void respond(QTcpSocket *sock, int code, const QByteArray &type, const QByteArray &body);
    void ensureFresh();

    QByteArray indexHtml();          // 非 const：要按配置刷新一次（标题也可能刚改过）
    QByteArray stateJson();

    PortalData *m_data = nullptr;
    QTcpServer m_server;
    QTimer *m_retry = nullptr;
    quint16 m_port = 8088;
    QString m_lastError;
    int m_served = 0;
    int m_pwFails = 0;            // 解锁失败次数（简单的防暴力：60 秒内 5 次就 429）
    qint64 m_pwFirstFailMs = 0;
    QString m_lastRequestAt;
    qint64 m_lastRefreshMs = 0;
};

#endif // PORTALWEBSERVER_H

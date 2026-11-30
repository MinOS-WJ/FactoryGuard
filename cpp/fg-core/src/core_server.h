#pragma once

#include <QHttpHeaders>
#include <QHttpServer>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTcpServer>

class QHttpServerRequest;
class QHttpServerResponder;

namespace factoryguard::core {

class CoreServer final : public QObject {
    Q_OBJECT

public:
    explicit CoreServer(QObject* parent = nullptr);

    void setStaticRoot(const QString& path);
    void enableM1TestFixtures(bool enabled);
    bool listen(const QHostAddress& address, quint16 port, QString* errorMessage);
    quint16 port() const;

private:
    void registerCommonRoutes();
    void registerM1TestFixtures();
    void acceptWebSockets();

    QHttpServerResponse health() const;
    QHttpServerResponse bootstrapStatus() const;
    QHttpServerResponse unavailableMedia() const;
    QHttpServerResponse staticResponse(const QHttpServerRequest& request) const;
    QHttpServerResponse rangeFixture(const QHttpServerRequest& request) const;
    void streamFixture(QHttpServerResponder& responder);

    QHttpServer server_;
    QTcpServer tcpServer_;
    QString staticRoot_;
    bool m1TestFixtures_ = false;
};

} // namespace factoryguard::core

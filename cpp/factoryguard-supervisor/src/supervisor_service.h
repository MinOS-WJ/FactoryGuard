#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QProcess>
#include <QSet>
#include <QStringList>

#include <map>
#include <memory>

class QLocalServer;
class QLocalSocket;

namespace factoryguard::supervisor {

enum class ManifestValidation { Formal, Fixture };

struct ModuleSpec {
    QString name;
    QString executable;
    QStringList arguments;
    QString workingDirectory;
    QMap<QString, QString> environment;
    QString protocol = "v2";
    QStringList dependsOn;
    int startupTimeoutMs = 10'000;
    int doctorTimeoutMs = 3'000;
    int shutdownTimeoutMs = 3000;
    int termTimeoutMs = 3000;
    bool autoStart = true;
};

class SupervisorService final : public QObject {
    Q_OBJECT

public:
    explicit SupervisorService(QObject* parent = nullptr);
    SupervisorService(const QStringList& allowedPeerExecutables, QObject* parent = nullptr);
    ~SupervisorService() override;

    bool loadManifest(const QString& path, QString* errorMessage,
                      ManifestValidation validation = ManifestValidation::Formal);
    bool listen(const QString& runtimeDirectory, QString* errorMessage);
    QString socketPath() const;
    QString runtimeDirectory() const;
    QString moduleSocketPath(const QString& name) const;

    QStringList moduleNames() const;
    bool startAll(QString* errorMessage);
    QJsonObject status() const;
    QJsonArray processList() const;
    bool startProcess(const QString& name, QString* errorMessage);
    bool stopProcess(const QString& name, QString* errorMessage);
    bool restartProcess(const QString& name, QString* errorMessage);
    bool tailLog(const QString& name, qint64 maxBytes, QJsonObject* result, QString* errorMessage) const;
    void shutdownAll();

signals:
    void shutdownRequested();

private:
    struct ModuleRuntime;

    void acceptConnections();
    bool peerMayCall(const QString& peerExecutable, const QString& method) const;
    void handleFrame(QLocalSocket* socket, const QByteArray& payload,
                     const QString& peerExecutable);
    QJsonObject dispatch(const QString& method, const QJsonObject& params, QString* errorMessage);
    bool sendResponse(QLocalSocket* socket, const QJsonValue& id, const QJsonObject& result,
                      const QJsonObject& error);
    bool prepareRuntimeDirectory(const QString& path, QString* errorMessage) const;
    QString pidFilePath(const QString& name) const;
    QString supervisorPidFilePath() const;
    QString logFilePath(const QString& name, bool errorLog) const;
    QString resolveRuntimeDirectory() const;
    bool writePidFile(const QString& name, qint64 pid, QString* errorMessage) const;
    void removeRuntimeFiles(const QString& name) const;
    QStringList startupOrder() const;
    QStringList shutdownOrder() const;
    bool protocolIsV2(const ModuleSpec& spec) const;
    bool callModule(const ModuleSpec& spec, const QString& method, int timeoutMs,
                    QJsonObject* result, QString* errorMessage) const;
    bool waitForReady(const ModuleRuntime& runtime, QString* errorMessage) const;
    bool requestModuleShutdown(const ModuleSpec& spec) const;

    QMap<QString, ModuleSpec> specs_;
    std::map<QString, std::unique_ptr<ModuleRuntime>> runtimes_;
    QLocalServer* server_ = nullptr;
    QString runtimeDirectory_;
    QString startedAt_;
    QStringList allowedPeerExecutables_;
    bool shuttingDown_ = false;
};

} // namespace factoryguard::supervisor

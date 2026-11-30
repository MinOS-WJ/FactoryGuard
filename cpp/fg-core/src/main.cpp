#include "core_server.h"
#include "fg_core.h"
#include "ipc_client.h"
#include "lifecycle_server.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QHostAddress>
#include <QTextStream>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QString::fromLatin1(factoryguard::core::kModuleName));
    QCoreApplication::setApplicationVersion(QString::fromLatin1(factoryguard::core::kVersion));

    QCommandLineParser parser;
    parser.setApplicationDescription("FactoryGuard v2 HTTP/WebSocket core");
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption hostOption({"H", "host"}, "Listen host.", "host", "127.0.0.1");
    QCommandLineOption portOption({"p", "port"}, "Listen port.", "port", "9995");
    QCommandLineOption webRootOption({"w", "web-root"}, "Vue production build root.", "path");
    QCommandLineOption ipcDirectoryOption("ipc-dir", "FactoryGuard Unix socket directory.", "path",
                                          factoryguard::core::IpcClient::defaultIpcDirectory());
    QCommandLineOption runDirectoryOption("run-dir", "Runtime directory for lifecycle IPC.",
                                          "path", QString());
    QCommandLineOption selftestOption("selftest", "Run the internal M1 self-test.");
    parser.addOption(hostOption);
    parser.addOption(portOption);
    parser.addOption(webRootOption);
    parser.addOption(ipcDirectoryOption);
    parser.addOption(runDirectoryOption);
    parser.addOption(selftestOption);
    parser.process(app);

    if (parser.isSet(selftestOption)) {
        QTextStream(stderr) << "fg-core selftest is provided by fg-core-selftest\n";
        return 2;
    }

    QHostAddress address;
    if (!address.setAddress(parser.value(hostOption))) {
        QTextStream(stderr) << "invalid listen host\n";
        return 2;
    }
    bool ok = false;
    const quint16 port = parser.value(portOption).toUShort(&ok);
    if (!ok) {
        QTextStream(stderr) << "invalid listen port\n";
        return 2;
    }

    factoryguard::core::CoreServer server;
    server.setIpcDirectory(parser.value(ipcDirectoryOption));
    server.setCookieSecure(qEnvironmentVariable("FG_COOKIE_SECURE").trimmed().toLower()
                           == QStringLiteral("true"));
    server.setOutboxEnabled(true);
    if (!parser.value(webRootOption).isEmpty()) {
        server.setStaticRoot(QDir(parser.value(webRootOption)).absolutePath());
    }
    QString error;
    if (!server.listen(address, port, &error)) {
        QTextStream(stderr) << error << '\n';
        return 3;
    }
    const QString runtimeDirectory = parser.isSet(runDirectoryOption)
        ? parser.value(runDirectoryOption)
        : (qEnvironmentVariable("FG_RUN_DIR").trimmed().isEmpty()
               ? parser.value(ipcDirectoryOption)
               : qEnvironmentVariable("FG_RUN_DIR").trimmed());
    factoryguard::core::CoreLifecycleServer lifecycle(
        runtimeDirectory,
        QStringLiteral("http://%1:%2").arg(address.toString()).arg(server.port()));
    if (!lifecycle.listen(&error)) {
        QTextStream(stderr) << error << '\n';
        return 4;
    }
    QObject::connect(&lifecycle, &factoryguard::core::CoreLifecycleServer::shutdownRequested,
                     &app, &QCoreApplication::quit);
    QTextStream(stdout) << "fg-core ready http://" << address.toString() << ':' << server.port()
                        << " lifecycle=" << lifecycle.socketPath() << '\n';
    return app.exec();
}

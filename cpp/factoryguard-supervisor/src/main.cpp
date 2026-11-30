#include "fg_supervisor.h"
#include "supervisor_service.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFileInfo>
#include <QTextStream>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QString::fromLatin1(factoryguard::supervisor::kModuleName));
    QCoreApplication::setApplicationVersion(QString::fromLatin1(factoryguard::supervisor::kVersion));

    QCommandLineParser parser;
    parser.setApplicationDescription("FactoryGuard v2 process lifecycle supervisor");
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption manifestOption({"m", "manifest"}, "JSON process manifest.", "path");
    QCommandLineOption runDirOption({"r", "run-dir"}, "Runtime directory.", "path");
    QCommandLineOption autostartOption("autostart", "Start all manifest modules after listening.");
    parser.addOption(manifestOption);
    parser.addOption(runDirOption);
    parser.addOption(autostartOption);
    parser.process(app);

    if (!parser.isSet(manifestOption)) {
        QTextStream(stderr) << "--manifest is required\n";
        return 2;
    }

    factoryguard::supervisor::SupervisorService service;
    QString error;
    if (!service.loadManifest(QFileInfo(parser.value(manifestOption)).absoluteFilePath(), &error)) {
        QTextStream(stderr) << error << '\n';
        return 3;
    }
    if (!service.listen(parser.isSet(runDirOption) ? parser.value(runDirOption) : QString(), &error)) {
        QTextStream(stderr) << error << '\n';
        return 4;
    }

    if (parser.isSet(autostartOption) && !service.startAll(&error)) {
        QTextStream(stderr) << error << '\n';
        service.shutdownAll();
        return 5;
    }

    QObject::connect(&service, &factoryguard::supervisor::SupervisorService::shutdownRequested,
                     &app, &QCoreApplication::quit);
    QTextStream(stdout) << "factoryguard-supervisor ready " << service.socketPath() << '\n';
    return app.exec();
}

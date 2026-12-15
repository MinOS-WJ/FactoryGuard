#include "egress_service.h"
#include "fg_egress.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFileInfo>
#include <QTextStream>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QString::fromLatin1(factoryguard::egress::kModuleName));
    QCoreApplication::setApplicationVersion(QString::fromLatin1(factoryguard::egress::kVersion));

    QCommandLineParser parser;
    parser.setApplicationDescription("FactoryGuard v2 controlled egress service");
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption runDirOption({"r", "run-dir"}, "Runtime directory.", "path");
    QCommandLineOption allowOriginOption({"a", "allow-origin"},
                                         "Allowed HTTP(S) origin; may be repeated.", "origin");
    parser.addOption(runDirOption);
    parser.addOption(allowOriginOption);
    parser.process(app);

    QStringList origins = parser.values(allowOriginOption);
    const QString configured = qEnvironmentVariable("FG_EGRESS_ALLOWED_ORIGINS");
    for (const QString& value : configured.split(',', Qt::SkipEmptyParts)) origins.append(value.trimmed());

    factoryguard::egress::EgressService service;
    QString error;
    if (origins.isEmpty()) {
        QTextStream(stderr) << "at least one --allow-origin or FG_EGRESS_ALLOWED_ORIGINS entry is required\n";
        return 2;
    }
    if (!service.setAllowedOrigins(origins, &error)) {
        QTextStream(stderr) << error << '\n';
        return 3;
    }
    if (!service.listen(parser.isSet(runDirOption) ? parser.value(runDirOption) : QString(), &error)) {
        QTextStream(stderr) << error << '\n';
        return 4;
    }
    QObject::connect(&service, &factoryguard::egress::EgressService::shutdownRequested,
                     &app, &QCoreApplication::quit);
    QTextStream(stdout) << "fg-egress ready " << service.socketPath() << '\n';
    return app.exec();
}

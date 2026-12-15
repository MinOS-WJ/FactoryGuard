#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace factoryguard::core {

struct OutboundValidation {
    bool ok = false;
    QString errorCode;
    QString errorMessage;
};

struct SituationEmailContent {
    QString reportId;
    QJsonArray recipients;
    QString subject;
    QString body;
    QString contentHash;
    QJsonObject review;
    OutboundValidation validation;
};

SituationEmailContent buildSituationEmail(const QJsonObject& report,
                                         const QJsonArray& requestedRecipients);

QString situationEmailContentHash(const QString& reportId, const QJsonArray& recipients,
                                  const QString& subject, const QString& body);

OutboundValidation validateSituationEmailContent(const QString& subject, const QString& body);

} // namespace factoryguard::core

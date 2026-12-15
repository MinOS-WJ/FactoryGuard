#pragma once

#include <QJsonObject>
#include <QString>

namespace factoryguard::core {

struct AgentReportBuildResult {
    QJsonObject report;
    QString error;
};

struct AgentReportValidation {
    bool valid = false;
    QString code;
    QString message;
};

AgentReportBuildResult buildRuleReport(const QJsonObject& snapshot);
QString buildAgentPrompt(const QJsonObject& snapshot);
AgentReportBuildResult parseLlmReport(const QString& content, const QJsonObject& snapshot);
AgentReportValidation validateAgentReport(const QJsonObject& report,
                                          const QJsonObject& snapshot);

} // namespace factoryguard::core

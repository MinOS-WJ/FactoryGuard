#pragma once

#include <QJsonObject>
#include <QString>

namespace factoryguard::agent {

struct AgentDialogueBuildResult {
    QJsonObject dialogue;
    QString error;
};

struct AgentDialogueValidation {
    bool valid = false;
    QString code;
    QString message;
};

QString classifyAgentQuestion(const QString& question);
AgentDialogueBuildResult buildAgentDialogue(const QJsonObject& snapshot,
                                            const QString& question);
AgentDialogueValidation validateAgentDialogue(const QJsonObject& dialogue,
                                              const QJsonObject& snapshot);

} // namespace factoryguard::agent

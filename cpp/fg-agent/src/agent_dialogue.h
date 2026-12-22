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

QString buildAgentDialoguePrompt(const QJsonObject& snapshot, const QString& question);
AgentDialogueBuildResult buildAgentDialogue(const QJsonObject& snapshot,
                                            const QString& question,
                                            const QJsonObject& degradation = {});
AgentDialogueBuildResult parseLlmDialogue(const QString& content, const QJsonObject& snapshot);
AgentDialogueValidation validateAgentDialogue(const QJsonObject& dialogue,
                                              const QJsonObject& snapshot);

} // namespace factoryguard::agent

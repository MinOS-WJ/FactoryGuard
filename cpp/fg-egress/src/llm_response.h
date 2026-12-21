#pragma once

#include <QByteArray>
#include <QString>

namespace factoryguard::egress {

bool extractLlmContent(const QByteArray& body, const QString& providerMode,
                       QString* content, QString* errorMessage,
                       QString* errorCode = nullptr);

} // namespace factoryguard::egress

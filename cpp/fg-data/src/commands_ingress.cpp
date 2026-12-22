#include "data_store.h"
#include "crypto.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <algorithm>
#include <cmath>

namespace {

constexpr qsizetype kMaxIngressBodyBytes = 1024 * 1024;
constexpr int kDefaultTimeWindowSeconds = 300;
constexpr int kDefaultReplayRetentionSeconds = 300;
constexpr int kDefaultObservedMaxAgeDays = 30;
constexpr int kDefaultRateLimitPerMinute = 600;

void ingressErr(ProjectError& e, const QString& code, const QString& message, bool retryable = false) {
    e.code = code;
    e.message = message;
    e.retryable = retryable;
}

bool prep(sqlite3* db, const QString& sql, sqlite3_stmt** stmt) {
    return sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, stmt, nullptr) == SQLITE_OK;
}

QString colText(sqlite3_stmt* stmt, int col) {
    const auto* value = sqlite3_column_text(stmt, col);
    return value ? QString::fromUtf8(reinterpret_cast<const char*>(value)) : QString();
}

qint64 colInt(sqlite3_stmt* stmt, int col) { return sqlite3_column_int64(stmt, col); }

bool safeId(const QString& value, int minLength = 1, int maxLength = 128) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._:-]{0,127}$"));
    return value.size() >= minLength && value.size() <= maxLength && pattern.match(value).hasMatch();
}

bool safeNonce(const QString& value) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9._:-]{16,128}$"));
    return pattern.match(value).hasMatch();
}

bool safeSignature(const QString& value) {
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{64}$"));
    return pattern.match(value).hasMatch();
}

bool finiteDouble(const QJsonValue& value, double& out) {
    if (!value.isDouble()) return false;
    out = value.toDouble();
    return std::isfinite(out);
}

bool integerValue(const QJsonValue& value, qint64& out) {
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    if (!std::isfinite(number) || std::floor(number) != number
        || number < -9007199254740992.0 || number > 9007199254740992.0) {
        return false;
    }
    out = static_cast<qint64>(number);
    return true;
}

int envInt(const char* name, int defaultValue, int minimum, int maximum) {
    bool ok = false;
    const int configured = qEnvironmentVariable(name).trimmed().toInt(&ok);
    return ok ? std::clamp(configured, minimum, maximum) : defaultValue;
}

QByteArray hexDecode(const QString& value) {
    return QByteArray::fromHex(value.toLatin1());
}

int jsonDepth(const QJsonValue& value, int depth = 0) {
    if (depth > 12) return depth;
    if (value.isObject()) {
        int maximum = depth;
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            maximum = std::max(maximum, jsonDepth(it.value(), depth + 1));
            if (maximum > 12) break;
        }
        return maximum;
    }
    if (value.isArray()) {
        int maximum = depth;
        for (const QJsonValue& item : value.toArray()) {
            maximum = std::max(maximum, jsonDepth(item, depth + 1));
            if (maximum > 12) break;
        }
        return maximum;
    }
    return depth;
}

QString headersDigest(const QJsonObject& headers) {
    const QString material = QStringLiteral("%1\n%2\n%3\n%4\n%5")
        .arg(headers.value(QStringLiteral("timestamp")).toString(),
             headers.value(QStringLiteral("nonce")).toString(),
             headers.value(QStringLiteral("sourceId")).toString(),
             headers.value(QStringLiteral("credentialId")).toString(),
             headers.value(QStringLiteral("signature")).toString());
    return fgSha256Hex(material.toUtf8());
}

QDateTime ingressNow() { return QDateTime::currentDateTimeUtc(); }
QString ingressNowString() { return ingressNow().toString(Qt::ISODateWithMs); }

bool truthyCapability(const QJsonArray& capabilities, const QString& capability) {
    return capabilities.contains(QJsonValue(capability));
}

struct IngressIdentity {
    QString sourceId;
    QString credentialId;
    QString sourceType;
    int sourceTypeVersion = 0;
    QString siteId;
    QString areaId;
    bool sourceEnabled = false;
    QJsonObject manifest;
    QJsonArray capabilities;
    QHash<QString, QJsonObject> points;
    QHash<QString, QJsonObject> eventMappings;
    QJsonObject extensionSchema;
};

bool parseManifestPoints(const QJsonObject& manifest, QHash<QString, QJsonObject>& points) {
    for (const QJsonValue& value : manifest.value(QStringLiteral("points")).toArray()) {
        if (!value.isObject()) return false;
        const QJsonObject point = value.toObject();
        const QString code = point.value(QStringLiteral("code")).toString();
        if (code.isEmpty() || points.contains(code)) return false;
        points.insert(code, point);
    }
    return true;
}

bool parseEventMappings(const QJsonObject& manifest, QHash<QString, QJsonObject>& mappings) {
    for (const QJsonValue& value : manifest.value(QStringLiteral("eventMappings")).toArray()) {
        if (!value.isObject()) return false;
        const QJsonObject mapping = value.toObject();
        const QString type = mapping.value(QStringLiteral("eventType")).toString();
        if (type.isEmpty() || mappings.contains(type)) return false;
        mappings.insert(type, mapping);
    }
    return true;
}

bool cidrAllowed(const QJsonArray& cidrs, const QString& remoteAddress) {
    if (cidrs.isEmpty()) return true;
    QString remoteText = remoteAddress.trimmed();
    if (remoteText.startsWith(QStringLiteral("::ffff:"), Qt::CaseInsensitive)) {
        remoteText = remoteText.mid(7);
    }
    const QHostAddress remote(remoteText);
    if (remote.isNull()) return false;
    for (const QJsonValue& value : cidrs) {
        const auto subnet = QHostAddress::parseSubnet(value.toString());
        if (subnet.first.isNull()) continue;
        if (remote.isInSubnet(subnet)) return true;
    }
    return false;
}

bool authenticateIngress(sqlite3* db, const QJsonObject& headers, const QString& rawBody,
                         const QString& remoteAddress, IngressIdentity& identity,
                         ProjectError& e, bool& sourceKnown) {
    sourceKnown = false;
    const QString sourceId = headers.value(QStringLiteral("sourceId")).toString();
    const QString credentialId = headers.value(QStringLiteral("credentialId")).toString();
    const QString timestamp = headers.value(QStringLiteral("timestamp")).toString();
    const QString nonce = headers.value(QStringLiteral("nonce")).toString();
    const QString signature = headers.value(QStringLiteral("signature")).toString();
    if (sourceId.isEmpty() || credentialId.isEmpty()) {
        ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
        return false;
    }
    if (!safeId(sourceId, 2, 64) || !safeId(credentialId)) {
        ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
        return false;
    }
    const int window = envInt("FG_INGRESS_TIME_WINDOW_SECONDS", kDefaultTimeWindowSeconds, 1, 3600);

    sqlite3_stmt* stmt = nullptr;
    if (!prep(db,
              "SELECT s.id,s.enabled,s.source_type,s.source_type_version,s.site_id,s.area_id,"
              "v.manifest_json,c.id,c.status,c.expires_at,c.allowed_cidrs_json,c.mtls_fingerprint,c.secret_cipher "
              "FROM source s JOIN source_type_version v ON v.source_type=s.source_type AND v.version=s.source_type_version "
              "JOIN source_credential c ON c.source_id=s.id AND c.id=? WHERE s.id=?",
              &stmt)) {
        ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
        return false;
    }
    sqlite3_bind_text(stmt, 1, credentialId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
        return false;
    }
    sourceKnown = true;
    identity.sourceId = colText(stmt, 0);
    identity.sourceEnabled = sqlite3_column_int(stmt, 1) == 1;
    identity.sourceType = colText(stmt, 2);
    identity.sourceTypeVersion = static_cast<int>(colInt(stmt, 3));
    identity.siteId = colText(stmt, 4);
    identity.areaId = colText(stmt, 5);
    identity.manifest = QJsonDocument::fromJson(colText(stmt, 6).toUtf8()).object();
    identity.credentialId = colText(stmt, 7);
    const QString credentialStatus = colText(stmt, 8);
    const QString expiresAt = sqlite3_column_type(stmt, 9) == SQLITE_NULL ? QString() : colText(stmt, 9);
    const QJsonArray allowedCidrs = QJsonDocument::fromJson(colText(stmt, 10).toUtf8()).array();
    const QString mtls = sqlite3_column_type(stmt, 11) == SQLITE_NULL ? QString() : colText(stmt, 11);
    const QByteArray cipher(reinterpret_cast<const char*>(sqlite3_column_blob(stmt, 12)), sqlite3_column_bytes(stmt, 12));
    sqlite3_finalize(stmt);

    if (credentialStatus != QStringLiteral("ACTIVE")) {
        ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
        return false;
    }
    if (!expiresAt.isEmpty()) {
        const QDateTime expiry = QDateTime::fromString(expiresAt, Qt::ISODateWithMs);
        if (!expiry.isValid() || expiry.toUTC() <= ingressNow().toUTC()) {
            ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
            return false;
        }
    }
    if (!safeNonce(nonce) || !safeSignature(signature)
        || !QRegularExpression(QStringLiteral("^[0-9]{1,20}$")).match(timestamp).hasMatch()) {
        ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
        return false;
    }
    bool timestampOk = false;
    const qint64 timestampSeconds = timestamp.toLongLong(&timestampOk);
    const qint64 nowSeconds = ingressNow().toSecsSinceEpoch();
    const qint64 timestampDelta = timestampSeconds >= nowSeconds
        ? timestampSeconds - nowSeconds : nowSeconds - timestampSeconds;
    if (!timestampOk || timestampSeconds <= 0 || timestampDelta > window) {
        ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
        return false;
    }
    QString decryptError;
    QByteArray plain = fgSecretUnprotect(cipher, &decryptError);
    if (plain.isEmpty()) {
        ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
        return false;
    }
    const QByteArray signing = timestamp.toUtf8() + '\n' + nonce.toUtf8() + '\n'
        + identity.sourceId.toUtf8() + '\n' + identity.credentialId.toUtf8() + '\n'
        + rawBody.toUtf8();
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digestLength = 0;
    const unsigned char* hmac = HMAC(EVP_sha256(), plain.constData(), plain.size(),
                                     reinterpret_cast<const unsigned char*>(signing.constData()),
                                     static_cast<size_t>(signing.size()), digest, &digestLength);
    const QByteArray provided = hexDecode(signature);
    const bool signatureOk = hmac && digestLength == 32 && provided.size() == 32
        && CRYPTO_memcmp(digest, provided.constData(), 32) == 0;
    OPENSSL_cleanse(plain.data(), static_cast<size_t>(plain.size()));
    plain.clear();
    if (!signatureOk) {
        ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
        return false;
    }
    if (!identity.sourceEnabled) {
        ingressErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("source is disabled"));
        return false;
    }
    if (!cidrAllowed(allowedCidrs, remoteAddress)) {
        ingressErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("source network is not allowed"));
        return false;
    }
    if (!mtls.isEmpty()) {
        // TLS client-certificate verification is not yet available at the HTTP
        // listener. Fail closed rather than accepting an unauthenticated header.
        ingressErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("client certificate verification is required"));
        return false;
    }
    if (!parseManifestPoints(identity.manifest, identity.points)
        || !parseEventMappings(identity.manifest, identity.eventMappings)) {
        ingressErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source manifest is invalid"));
        return false;
    }
    identity.capabilities = identity.manifest.value(QStringLiteral("capabilities")).toArray();
    identity.extensionSchema = identity.manifest.value(QStringLiteral("extensions")).toObject();
    return true;
}

bool validateSchemaValue(const QJsonObject& schema, const QJsonValue& value, QString& reason) {
    const QString dataType = schema.value(QStringLiteral("dataType")).toString();
    if (dataType == QStringLiteral("string")) {
        if (!value.isString()) {
            reason = QStringLiteral("expected string");
            return false;
        }
        qint64 maxLength = 0;
        if (!integerValue(schema.value(QStringLiteral("maxLength")), maxLength)
            || value.toString().size() > maxLength) {
            reason = QStringLiteral("string is too long");
            return false;
        }
        const QJsonArray enumValues = schema.value(QStringLiteral("enumValues")).toArray();
        if (!enumValues.isEmpty() && !enumValues.contains(value)) {
            reason = QStringLiteral("value is not in enum");
            return false;
        }
        return true;
    }
    if (dataType == QStringLiteral("boolean")) {
        if (!value.isBool()) reason = QStringLiteral("expected boolean");
        return value.isBool();
    }
    if (dataType == QStringLiteral("integer")) {
        qint64 number = 0;
        if (!integerValue(value, number)) {
            reason = QStringLiteral("expected integer");
            return false;
        }
        double minimum = 0;
        double maximum = 0;
        if (finiteDouble(schema.value(QStringLiteral("minimum")), minimum)
            && finiteDouble(schema.value(QStringLiteral("maximum")), maximum)
            && (number < minimum || number > maximum)) {
            reason = QStringLiteral("integer is out of range");
            return false;
        }
        return true;
    }
    if (dataType == QStringLiteral("number")) {
        double number = 0;
        if (!finiteDouble(value, number)) {
            reason = QStringLiteral("expected number");
            return false;
        }
        double minimum = 0;
        double maximum = 0;
        if ((schema.contains(QStringLiteral("minimum")) && finiteDouble(schema.value(QStringLiteral("minimum")), minimum) && number < minimum)
            || (schema.contains(QStringLiteral("maximum")) && finiteDouble(schema.value(QStringLiteral("maximum")), maximum) && number > maximum)) {
            reason = QStringLiteral("number is out of range");
            return false;
        }
        return true;
    }
    reason = QStringLiteral("unknown schema dataType");
    return false;
}

bool validateExtensions(const QJsonObject& extensions, const QJsonObject& schema, QString& reason) {
    for (auto it = extensions.begin(); it != extensions.end(); ++it) {
        const QJsonObject definition = schema.value(it.key()).toObject();
        if (definition.isEmpty()) {
            reason = QStringLiteral("extension key is not declared");
            return false;
        }
        if (!validateSchemaValue(definition, it.value(), reason)) return false;
    }
    return true;
}

bool validateTelemetry(const QJsonObject& payload, const IngressIdentity& identity,
                       ProjectError& e) {
    static const QSet<QString> allowed{QStringLiteral("points"), QStringLiteral("sampleId")};
    for (auto it = payload.begin(); it != payload.end(); ++it) {
        if (!allowed.contains(it.key())) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("telemetry payload contains an unsupported field"));
            return false;
        }
    }
    if (payload.contains(QStringLiteral("sampleId")) && !payload.value(QStringLiteral("sampleId")).isNull()) {
        if (!payload.value(QStringLiteral("sampleId")).isString()
            || !safeId(payload.value(QStringLiteral("sampleId")).toString())) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sampleId is invalid"));
            return false;
        }
    }
    if (!payload.value(QStringLiteral("points")).isArray()
        || payload.value(QStringLiteral("points")).toArray().isEmpty()
        || payload.value(QStringLiteral("points")).toArray().size() > 100) {
        ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("points must contain 1 to 100 items"));
        return false;
    }
    if (payload.contains(QStringLiteral("sampleId")) && !payload.value(QStringLiteral("sampleId")).isNull()
        && payload.value(QStringLiteral("points")).toArray().size() != 1) {
        ingressErr(e, QStringLiteral("VALIDATION_FAILED"),
                  QStringLiteral("sampleId is only valid for a single-point telemetry message"));
        return false;
    }
    QSet<QString> seen;
    for (const QJsonValue& value : payload.value(QStringLiteral("points")).toArray()) {
        if (!value.isObject()) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("telemetry point must be an object"));
            return false;
        }
        const QJsonObject item = value.toObject();
        static const QSet<QString> allowedPoint{
            QStringLiteral("code"), QStringLiteral("value"), QStringLiteral("unit"), QStringLiteral("quality")
        };
        for (auto it = item.begin(); it != item.end(); ++it) {
            if (!allowedPoint.contains(it.key())) {
                ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("telemetry point contains an unsupported field"));
                return false;
            }
        }
        const QString code = item.value(QStringLiteral("code")).toString();
        if (!safeId(code) || seen.contains(code)) {
            ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry point code is invalid or duplicated"));
            return false;
        }
        seen.insert(code);
        const auto pointIt = identity.points.constFind(code);
        if (pointIt == identity.points.cend()) {
            ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry point is not declared"));
            return false;
        }
        const QJsonObject definition = pointIt.value();
        const QString dataType = definition.value(QStringLiteral("dataType")).toString();
        const QJsonValue valueJson = item.value(QStringLiteral("value"));
        if (dataType == QStringLiteral("number")) {
            double number = 0;
            if (!finiteDouble(valueJson, number)) {
                ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry point type is invalid"));
                return false;
            }
            double minimum = 0, maximum = 0;
            if (finiteDouble(definition.value(QStringLiteral("minimum")), minimum)
                && finiteDouble(definition.value(QStringLiteral("maximum")), maximum)
                && (number < minimum || number > maximum)) {
                ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry value is out of range"));
                return false;
            }
        } else if (dataType == QStringLiteral("integer")) {
            qint64 number = 0;
            if (!integerValue(valueJson, number)) {
                ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry point type is invalid"));
                return false;
            }
            double minimum = 0, maximum = 0;
            if (finiteDouble(definition.value(QStringLiteral("minimum")), minimum)
                && finiteDouble(definition.value(QStringLiteral("maximum")), maximum)
                && (number < minimum || number > maximum)) {
                ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry value is out of range"));
                return false;
            }
        } else if (dataType == QStringLiteral("boolean")) {
            if (!valueJson.isBool()) {
                ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry point type is invalid"));
                return false;
            }
        } else if (dataType == QStringLiteral("string")) {
            qint64 maxLength = 0;
            if (!valueJson.isString() || !integerValue(definition.value(QStringLiteral("maxLength")), maxLength)
                || valueJson.toString().size() > maxLength) {
                ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry string is invalid or too long"));
                return false;
            }
            const QJsonArray enumValues = definition.value(QStringLiteral("enumValues")).toArray();
            if (!enumValues.isEmpty() && !enumValues.contains(valueJson)) {
                ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry string is not in enum"));
                return false;
            }
        } else {
            ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry point definition is invalid"));
            return false;
        }
        const QString declaredUnit = definition.value(QStringLiteral("unit")).toString();
        if (declaredUnit.isEmpty()) {
            if (item.contains(QStringLiteral("unit")) && !item.value(QStringLiteral("unit")).isNull()
                && !item.value(QStringLiteral("unit")).toString().isEmpty()) {
                ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry unit is not allowed"));
                return false;
            }
        } else {
            if (!item.value(QStringLiteral("unit")).isString()
                || item.value(QStringLiteral("unit")).toString() != declaredUnit) {
                ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry unit does not match SourceType"));
                return false;
            }
        }
        if (item.contains(QStringLiteral("quality"))) {
            if (!item.value(QStringLiteral("quality")).isString()
                || QSet<QString>{QStringLiteral("GOOD"), QStringLiteral("UNCERTAIN"), QStringLiteral("BAD")}
                       .contains(item.value(QStringLiteral("quality")).toString()) == false) {
                ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry quality is invalid"));
                return false;
            }
        }
    }
    return true;
}

bool validateEvent(const QJsonObject& payload, const IngressIdentity& identity, ProjectError& e) {
    static const QSet<QString> allowed{
        QStringLiteral("eventType"), QStringLiteral("severity"), QStringLiteral("sourceEventId"),
        QStringLiteral("rawCode"), QStringLiteral("attributes")
    };
    for (auto it = payload.begin(); it != payload.end(); ++it) {
        if (!allowed.contains(it.key())) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("event payload contains an unsupported field"));
            return false;
        }
    }
    const QString eventType = payload.value(QStringLiteral("eventType")).toString();
    if (!safeId(eventType) || !identity.eventMappings.contains(eventType)) {
        ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("eventType is not declared"));
        return false;
    }
    if (payload.contains(QStringLiteral("severity"))) {
        const QString severity = payload.value(QStringLiteral("severity")).toString();
        if (!payload.value(QStringLiteral("severity")).isString()
            || !QSet<QString>{QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high"), QStringLiteral("critical")}.contains(severity)) {
            ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("event severity is invalid"));
            return false;
        }
    }
    for (const QString& field : {QStringLiteral("sourceEventId"), QStringLiteral("rawCode")}) {
        if (payload.contains(field) && !payload.value(field).isNull()) {
            if (!payload.value(field).isString() || !safeId(payload.value(field).toString())) {
                ingressErr(e, QStringLiteral("BAD_REQUEST"), field + QStringLiteral(" is invalid"));
                return false;
            }
        }
    }
    const QJsonObject mapping = identity.eventMappings.value(eventType);
    const QJsonObject attributeSchema = mapping.value(QStringLiteral("attributes")).toObject();
    if (payload.contains(QStringLiteral("attributes"))) {
        if (!payload.value(QStringLiteral("attributes")).isObject()) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("event attributes must be an object"));
            return false;
        }
        QString reason;
        if (!validateExtensions(payload.value(QStringLiteral("attributes")).toObject(), attributeSchema, reason)) {
            ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("event attributes are invalid"));
            return false;
        }
    }
    return true;
}

bool validateStatusPayload(const QJsonObject& payload, ProjectError& e) {
    static const QSet<QString> allowed{
        QStringLiteral("status"), QStringLiteral("firmwareVersion"),
        QStringLiteral("battery"), QStringLiteral("signalQuality")
    };
    for (auto it = payload.begin(); it != payload.end(); ++it) {
        if (!allowed.contains(it.key())) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("heartbeat/status payload contains an unsupported field"));
            return false;
        }
    }
    if (payload.contains(QStringLiteral("status"))) {
        const QString status = payload.value(QStringLiteral("status")).toString();
        if (!payload.value(QStringLiteral("status")).isString()
            || !QSet<QString>{QStringLiteral("ONLINE"), QStringLiteral("OFFLINE"), QStringLiteral("DEGRADED")}.contains(status)) {
            ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("device status is invalid"));
            return false;
        }
    }
    if (payload.contains(QStringLiteral("firmwareVersion"))) {
        if (!payload.value(QStringLiteral("firmwareVersion")).isString()
            || payload.value(QStringLiteral("firmwareVersion")).toString().size() > 64) {
            ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("firmwareVersion is invalid"));
            return false;
        }
    }
    if (payload.contains(QStringLiteral("battery"))) {
        double battery = 0;
        if (!finiteDouble(payload.value(QStringLiteral("battery")), battery) || battery < 0 || battery > 100) {
            ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("battery is invalid"));
            return false;
        }
    }
    if (payload.contains(QStringLiteral("signalQuality"))) {
        double signal = 0;
        if (!finiteDouble(payload.value(QStringLiteral("signalQuality")), signal)) {
            ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("signalQuality is invalid"));
            return false;
        }
    }
    return true;
}

struct EnvelopeMeta {
    QString messageId;
    QString messageKind;
    QString observedAt;
    bool hasSequence = false;
    qint64 sequence = 0;
    QByteArray canonicalBody;
    QString bodyHash;
};

bool validateEnvelope(const QJsonObject& envelope, const IngressIdentity& identity,
                      EnvelopeMeta& meta, ProjectError& e) {
    static const QSet<QString> allowed{
        QStringLiteral("schemaVersion"), QStringLiteral("messageId"), QStringLiteral("messageKind"),
        QStringLiteral("sourceId"), QStringLiteral("sourceType"), QStringLiteral("sourceTypeVersion"),
        QStringLiteral("siteId"), QStringLiteral("areaId"), QStringLiteral("observedAt"),
        QStringLiteral("sequence"), QStringLiteral("payload"), QStringLiteral("extensions")
    };
    for (auto it = envelope.begin(); it != envelope.end(); ++it) {
        if (!allowed.contains(it.key())) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown ingress envelope field"));
            return false;
        }
    }
    for (const QString& key : {QStringLiteral("schemaVersion"), QStringLiteral("messageId"),
                               QStringLiteral("messageKind"), QStringLiteral("sourceId"),
                               QStringLiteral("sourceType"), QStringLiteral("sourceTypeVersion"),
                               QStringLiteral("siteId"), QStringLiteral("areaId"),
                               QStringLiteral("observedAt"), QStringLiteral("payload")}) {
        if (!envelope.contains(key)) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("ingress envelope is incomplete"));
            return false;
        }
    }
    if (envelope.value(QStringLiteral("schemaVersion")).toString() != QStringLiteral("factoryguard.ingress/v1")) {
        ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unsupported ingress schemaVersion"));
        return false;
    }
    const QString messageId = envelope.value(QStringLiteral("messageId")).toString();
    if (!safeId(messageId)) {
        ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid messageId"));
        return false;
    }
    const QString messageKind = envelope.value(QStringLiteral("messageKind")).toString();
    if (messageKind != QStringLiteral("telemetry") && messageKind != QStringLiteral("event")
        && messageKind != QStringLiteral("heartbeat") && messageKind != QStringLiteral("status")) {
        ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid messageKind"));
        return false;
    }
    if (envelope.value(QStringLiteral("sourceId")).toString() != identity.sourceId) {
        ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
        return false;
    }
    if (envelope.value(QStringLiteral("siteId")).toString() != identity.siteId
        || envelope.value(QStringLiteral("areaId")).toString() != identity.areaId) {
        ingressErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("source binding is not allowed"));
        return false;
    }
    qint64 version = 0;
    if (!integerValue(envelope.value(QStringLiteral("sourceTypeVersion")), version) || version <= 0) {
        ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid sourceTypeVersion"));
        return false;
    }
    if (envelope.value(QStringLiteral("sourceType")).toString() != identity.sourceType
        || version != identity.sourceTypeVersion) {
        ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("sourceType or version does not match Source"));
        return false;
    }
    const QString kindCapability = messageKind;
    if (!truthyCapability(identity.capabilities, kindCapability)) {
        ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("messageKind is not supported by SourceType"));
        return false;
    }
    const QString observedText = envelope.value(QStringLiteral("observedAt")).toString();
    if (!envelope.value(QStringLiteral("observedAt")).isString()
        || !(observedText.endsWith('Z') || observedText.endsWith(QStringLiteral("+00:00")))) {
        ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("observedAt must be UTC ISO 8601"));
        return false;
    }
    const QDateTime observed = QDateTime::fromString(observedText, Qt::ISODateWithMs);
    if (!observed.isValid()) {
        ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("observedAt must be UTC ISO 8601"));
        return false;
    }
    const QDateTime now = ingressNow();
    const int maxAgeDays = envInt("FG_INGRESS_OBSERVED_MAX_AGE_DAYS", kDefaultObservedMaxAgeDays, 1, 3650);
    if (observed.toUTC() > now.addSecs(300) || observed.toUTC() < now.addDays(-maxAgeDays)) {
        ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("observedAt is outside the allowed time window"));
        return false;
    }
    if (envelope.contains(QStringLiteral("sequence")) && !envelope.value(QStringLiteral("sequence")).isNull()) {
        if (!integerValue(envelope.value(QStringLiteral("sequence")), meta.sequence) || meta.sequence < 0) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sequence must be a non-negative integer"));
            return false;
        }
        meta.hasSequence = true;
    }
    if (!envelope.value(QStringLiteral("payload")).isObject()) {
        ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("payload must be an object"));
        return false;
    }
    if (envelope.contains(QStringLiteral("extensions"))) {
        if (!envelope.value(QStringLiteral("extensions")).isObject()) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("extensions must be an object"));
            return false;
        }
        QString reason;
        if (!validateExtensions(envelope.value(QStringLiteral("extensions")).toObject(), identity.extensionSchema, reason)) {
            ingressErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("extensions are invalid"));
            return false;
        }
    }
    const QJsonObject payload = envelope.value(QStringLiteral("payload")).toObject();
    bool valid = false;
    if (messageKind == QStringLiteral("telemetry")) valid = validateTelemetry(payload, identity, e);
    else if (messageKind == QStringLiteral("event")) valid = validateEvent(payload, identity, e);
    else valid = validateStatusPayload(payload, e);
    if (!valid) return false;
    meta.messageId = messageId;
    meta.messageKind = messageKind;
    meta.observedAt = observed.toUTC().toString(Qt::ISODateWithMs);
    meta.canonicalBody = QJsonDocument(envelope).toJson(QJsonDocument::Compact);
    if (meta.canonicalBody.size() > kMaxIngressBodyBytes) {
        ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("ingress message exceeds 1 MiB"));
        return false;
    }
    meta.bodyHash = fgSha256Hex(meta.canonicalBody);
    return true;
}

bool updateHealth(sqlite3* db, const QString& sourceId, bool accepted, bool duplicate,
                  bool authFailure, bool rejected, bool hasSequence, qint64 sequence,
                  double latencyMs, const QString& errorCode) {
    if (sourceId.isEmpty()) return true;
    const QString now = ingressNowString();
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, "INSERT OR IGNORE INTO source_health(source_id,credential_status,updated_at) VALUES(?, 'NONE', ?)", &stmt)) return false;
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, now.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    qint64 lastSequence = 0;
    bool hasLastSequence = false;
    qint64 acceptedCount = 0;
    double averageLatency = 0;
    if (!prep(db, "SELECT last_sequence,accepted_messages,average_ingress_latency FROM source_health WHERE source_id=?", &stmt)) return false;
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        hasLastSequence = sqlite3_column_type(stmt, 0) != SQLITE_NULL;
        lastSequence = colInt(stmt, 0);
        acceptedCount = colInt(stmt, 1);
        averageLatency = sqlite3_column_double(stmt, 2);
    }
    sqlite3_finalize(stmt);
    qint64 gap = 0;
    bool newHasLastSequence = hasLastSequence;
    qint64 newLastSequence = lastSequence;
    if (accepted && hasSequence) {
        if (!hasLastSequence) {
            newHasLastSequence = true;
            newLastSequence = sequence;
        } else if (sequence > lastSequence) {
            if (sequence > lastSequence + 1) gap = sequence - lastSequence - 1;
            newLastSequence = sequence;
        }
    }
    double newAverage = averageLatency;
    if (accepted && latencyMs >= 0) {
        newAverage = acceptedCount > 0
            ? (averageLatency * static_cast<double>(acceptedCount) + latencyMs) / static_cast<double>(acceptedCount + 1)
            : latencyMs;
    }
    if (!prep(db,
              "UPDATE source_health SET last_seen_at=COALESCE(?,last_seen_at),last_sequence=?,sequence_gap_count=sequence_gap_count+?,"
              "accepted_messages=accepted_messages+?,duplicate_messages=duplicate_messages+?,"
              "rejected_messages=rejected_messages+?,auth_failures=auth_failures+?,"
              "average_ingress_latency=?,last_error_code=?,updated_at=? WHERE source_id=?", &stmt)) {
        return false;
    }
    if (accepted || duplicate) sqlite3_bind_text(stmt, 1, now.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    else sqlite3_bind_null(stmt, 1);
    if (newHasLastSequence) sqlite3_bind_int64(stmt, 2, newLastSequence);
    else sqlite3_bind_null(stmt, 2);
    sqlite3_bind_int64(stmt, 3, gap);
    sqlite3_bind_int(stmt, 4, accepted ? 1 : 0);
    sqlite3_bind_int(stmt, 5, duplicate ? 1 : 0);
    sqlite3_bind_int(stmt, 6, rejected ? 1 : 0);
    sqlite3_bind_int(stmt, 7, authFailure ? 1 : 0);
    sqlite3_bind_double(stmt, 8, newAverage);
    if (errorCode.isEmpty() || accepted) sqlite3_bind_null(stmt, 9);
    else sqlite3_bind_text(stmt, 9, errorCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 10, now.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 11, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

QJsonObject safeAuditDetail(const QString& receiptId, const QString& messageId,
                            const QString& sourceId, const QString& status,
                            const QString& errorCode) {
    QJsonObject detail;
    if (!receiptId.isEmpty()) detail.insert(QStringLiteral("receiptId"), receiptId);
    if (!messageId.isEmpty()) detail.insert(QStringLiteral("messageId"), messageId);
    if (!sourceId.isEmpty()) detail.insert(QStringLiteral("sourceId"), sourceId);
    if (!status.isEmpty()) detail.insert(QStringLiteral("status"), status);
    if (!errorCode.isEmpty()) detail.insert(QStringLiteral("errorCode"), errorCode);
    return detail;
}

QString traceValue(const QJsonObject& params) {
    QString trace = params.value(QStringLiteral("traceId")).toString();
    if (trace.size() > 128 || !safeId(trace)) return {};
    return trace;
}

struct MessageResult {
    QJsonObject response;
    ProjectError error;
    bool duplicate = false;
    bool accepted = false;
    bool healthUpdated = false;
    QString receiptId;
    QString messageId;
    QString errorCode;
};

QJsonObject messageResponse(const QString& receiptId, const QString& messageId,
                            bool duplicate, const QString& acceptedAt) {
    return QJsonObject{{QStringLiteral("receiptId"), receiptId},
                       {QStringLiteral("messageId"), messageId},
                       {QStringLiteral("duplicate"), duplicate},
                       {QStringLiteral("status"), QStringLiteral("ACCEPTED")},
                       {QStringLiteral("acceptedAt"), acceptedAt}};
}

MessageResult acceptValidatedEnvelope(sqlite3* db, const IngressIdentity& identity,
                                      const QJsonObject& envelope, const EnvelopeMeta& meta,
                                      const QByteArray& rawBytes, const QString& headersDigest,
                                      const QString& traceId, double latencyMs) {
    MessageResult result;
    QString receiptId, receivedAt, existingBodyHash, existingReceivedAt;
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, "SELECT id,body_hash,received_at FROM ingress_message WHERE source_id=? AND message_id=?",
              &stmt)) {
        ingressErr(result.error, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
        return result;
    }
    sqlite3_bind_text(stmt, 1, identity.sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, meta.messageId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool existed = sqlite3_step(stmt) == SQLITE_ROW;
    if (existed) {
        receiptId = colText(stmt, 0);
        existingBodyHash = colText(stmt, 1);
        existingReceivedAt = colText(stmt, 2);
    }
    sqlite3_finalize(stmt);
    if (existed) {
        if (existingBodyHash == meta.bodyHash) {
            result.duplicate = true;
            result.receiptId = receiptId;
            result.messageId = meta.messageId;
            result.response = messageResponse(receiptId, meta.messageId, true, existingReceivedAt);
            result.healthUpdated = updateHealth(db, identity.sourceId, false, true, false, false, false, 0, latencyMs, {});
            return result;
        }
        ingressErr(result.error, QStringLiteral("CONFLICT"), QStringLiteral("messageId conflict"));
        result.errorCode = QStringLiteral("CONFLICT");
        result.healthUpdated = updateHealth(db, identity.sourceId, false, false, false, true, false, 0, latencyMs, result.errorCode);
        return result;
    }
    receiptId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    receivedAt = ingressNowString();
    if (!prep(db,
              "INSERT INTO ingress_message(id,source_id,message_id,message_kind,source_type,source_type_version,site_id,area_id,"
              "sequence,observed_at,body_hash,raw_body,headers_digest,credential_id,status,error_code,trace_id,received_at,processed_at) "
              "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,'VALIDATED',NULL,?,?,NULL)",
              &stmt)) {
        ingressErr(result.error, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
        return result;
    }
    sqlite3_bind_text(stmt, 1, receiptId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, identity.sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, meta.messageId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, meta.messageKind.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, identity.sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 6, identity.sourceTypeVersion);
    sqlite3_bind_text(stmt, 7, identity.siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 8, identity.areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (meta.hasSequence) sqlite3_bind_int64(stmt, 9, meta.sequence);
    else sqlite3_bind_null(stmt, 9);
    sqlite3_bind_text(stmt, 10, meta.observedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 11, meta.bodyHash.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_blob(stmt, 12, rawBytes.constData(), rawBytes.size(), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 13, headersDigest.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 14, identity.credentialId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (traceId.isEmpty()) sqlite3_bind_null(stmt, 15); else sqlite3_bind_text(stmt, 15, traceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 16, receivedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) {
        // The unique (source_id,message_id) constraint is the final race guard.
        if (rc == SQLITE_CONSTRAINT) {
            return result = [&]() {
                MessageResult retry;
                sqlite3_stmt* lookup = nullptr;
                if (prep(db, "SELECT id,body_hash,received_at FROM ingress_message WHERE source_id=? AND message_id=?", &lookup)) {
                    sqlite3_bind_text(lookup, 1, identity.sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                    sqlite3_bind_text(lookup, 2, meta.messageId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                    if (sqlite3_step(lookup) == SQLITE_ROW) {
                        const QString existingId = colText(lookup, 0);
                        const QString existingHash = colText(lookup, 1);
                        const QString existingAt = colText(lookup, 2);
                        retry.receiptId = existingId;
                        retry.messageId = meta.messageId;
                        if (existingHash == meta.bodyHash) {
                            retry.duplicate = true;
                            retry.response = messageResponse(existingId, meta.messageId, true, existingAt);
                            retry.healthUpdated = updateHealth(db, identity.sourceId, false, true, false,
                                                               false, false, 0, latencyMs, {});
                        } else {
                            ingressErr(retry.error, QStringLiteral("CONFLICT"), QStringLiteral("messageId conflict"));
                            retry.healthUpdated = updateHealth(db, identity.sourceId, false, false, false,
                                                               true, false, 0, latencyMs, retry.error.code);
                        }
                    }
                    sqlite3_finalize(lookup);
                }
                if (!retry.error.isError() && retry.receiptId.isEmpty()) ingressErr(retry.error, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                return retry;
            }();
        }
        ingressErr(result.error, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
        return result;
    }
    result.accepted = true;
    result.receiptId = receiptId;
    result.messageId = meta.messageId;
    result.response = messageResponse(receiptId, meta.messageId, false, receivedAt);
    result.healthUpdated = updateHealth(db, identity.sourceId, true, false, false, false,
                                        meta.hasSequence, meta.sequence, latencyMs, {});
    return result;
}

enum class NonceInsertResult { Inserted, Replay, Unavailable };

NonceInsertResult insertNonce(sqlite3* db, const IngressIdentity& identity,
                              const QString& nonce, const QString& expiresAt) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, "DELETE FROM ingress_nonce WHERE source_id=? AND nonce=? AND expires_at<=?",
              &stmt)) return NonceInsertResult::Unavailable;
    const QString now = ingressNowString();
    sqlite3_bind_text(stmt, 1, identity.sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, nonce.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, now.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) return NonceInsertResult::Unavailable;

    if (!prep(db, "SELECT 1 FROM ingress_nonce WHERE source_id=? AND nonce=?", &stmt))
        return NonceInsertResult::Unavailable;
    sqlite3_bind_text(stmt, 1, identity.sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, nonce.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc == SQLITE_ROW) return NonceInsertResult::Replay;
    if (rc != SQLITE_DONE) return NonceInsertResult::Unavailable;

    if (!prep(db, "INSERT INTO ingress_nonce(source_id,nonce,credential_id,seen_at,expires_at) VALUES(?,?,?,?,?)", &stmt))
        return NonceInsertResult::Unavailable;
    sqlite3_bind_text(stmt, 1, identity.sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, nonce.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, identity.credentialId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, now.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, expiresAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc == SQLITE_DONE) return NonceInsertResult::Inserted;
    if (rc == SQLITE_CONSTRAINT) return NonceInsertResult::Replay;
    return NonceInsertResult::Unavailable;
}

bool commitOrRollback(sqlite3* db) {
    if (sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK) return true;
    sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    return false;
}

bool allowRateToken(QHash<QString, QList<qint64>>& windows, const QString& sourceId,
                    QElapsedTimer& timer, int limit, int windowSeconds) {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QList<qint64>& values = windows[sourceId];
    const qint64 cutoff = now - static_cast<qint64>(windowSeconds) * 1000;
    while (!values.isEmpty() && values.first() <= cutoff) values.removeFirst();
    if (values.size() >= limit) return false;
    values.append(now);
    Q_UNUSED(timer);
    return true;
}

QJsonObject safeReceipt(const QJsonObject& row) {
    QJsonObject out{{QStringLiteral("receiptId"), row.value(QStringLiteral("receiptId"))},
                    {QStringLiteral("messageId"), row.value(QStringLiteral("messageId"))},
                    {QStringLiteral("sourceId"), row.value(QStringLiteral("sourceId"))},
                    {QStringLiteral("status"), row.value(QStringLiteral("status"))},
                    {QStringLiteral("acceptedAt"), row.value(QStringLiteral("acceptedAt"))},
                    {QStringLiteral("processedAt"), row.value(QStringLiteral("processedAt"))},
                    {QStringLiteral("errorCode"), row.value(QStringLiteral("errorCode"))}};
    return out;
}

bool loadReceiptRow(sqlite3* db, const QString& receiptId, const QString& sourceId, QJsonObject& out) {
    sqlite3_stmt* stmt = nullptr;
    const QString sql = sourceId.isEmpty()
        ? QStringLiteral("SELECT id,message_id,source_id,status,received_at,processed_at,error_code FROM ingress_message WHERE id=?")
        : QStringLiteral("SELECT id,message_id,source_id,status,received_at,processed_at,error_code FROM ingress_message WHERE id=? AND source_id=?");
    if (!prep(db, sql, &stmt)) return false;
    sqlite3_bind_text(stmt, 1, receiptId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (!sourceId.isEmpty()) sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return false;
    }
    out = QJsonObject{{QStringLiteral("receiptId"), colText(stmt, 0)},
                      {QStringLiteral("messageId"), colText(stmt, 1)},
                      {QStringLiteral("sourceId"), colText(stmt, 2)},
                      {QStringLiteral("status"), colText(stmt, 3)},
                      {QStringLiteral("acceptedAt"), colText(stmt, 4)},
                      {QStringLiteral("processedAt"), sqlite3_column_type(stmt, 5) == SQLITE_NULL ? QJsonValue(QJsonValue::Null) : QJsonValue(colText(stmt, 5))},
                      {QStringLiteral("errorCode"), sqlite3_column_type(stmt, 6) == SQLITE_NULL ? QJsonValue(QJsonValue::Null) : QJsonValue(colText(stmt, 6))}};
    sqlite3_finalize(stmt);
    return true;
}

bool hasBatchShape(const QJsonObject& object, QJsonArray& messages, ProjectError& e) {
    static const QSet<QString> allowed{QStringLiteral("schemaVersion"), QStringLiteral("messages")};
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (!allowed.contains(it.key())) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown batch field"));
            return false;
        }
    }
    if (object.value(QStringLiteral("schemaVersion")).toString() != QStringLiteral("factoryguard.ingress/batch-v1")
        || !object.value(QStringLiteral("messages")).isArray()
        || object.value(QStringLiteral("messages")).toArray().isEmpty()
        || object.value(QStringLiteral("messages")).toArray().size() > 500) {
        ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid batch envelope"));
        return false;
    }
    messages = object.value(QStringLiteral("messages")).toArray();
    return true;
}

} // namespace

QJsonObject DataStore::methodIngress(const QString& method, const QJsonObject& p, ProjectError& e) {
    const QJsonObject headers = p.value(QStringLiteral("authHeaders")).toObject();
    const QString rawBody = p.value(QStringLiteral("rawBody")).toString();
    const QString traceId = traceValue(p);

    if (method == QStringLiteral("ingress.nonce.prune")) {
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "DELETE FROM ingress_nonce WHERE expires_at<=?", &stmt, nullptr)) {
            ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
            return {};
        }
        sqlite3_bind_text(stmt, 1, ingressNowString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        const int changed = ok ? sqlite3_changes(db_) : 0;
        sqlite3_finalize(stmt);
        if (!ok) {
            ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
            return {};
        }
        return QJsonObject{{QStringLiteral("deleted"), changed}};
    }

    if (method == QStringLiteral("ingress.message.accept") || method == QStringLiteral("ingress.batch.accept")) {
        if (rawBody.toUtf8().size() > kMaxIngressBodyBytes) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("ingress message exceeds 1 MiB"));
            return {};
        }
        const bool batchMode = method == QStringLiteral("ingress.batch.accept");
        QJsonParseError parseError;
        const QJsonDocument rawDocument = QJsonDocument::fromJson(rawBody.toUtf8(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !rawDocument.isObject()) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid ingress JSON"));
            return {};
        }
        if (jsonDepth(rawDocument.object()) > 12) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("ingress JSON exceeds maximum depth"));
            return {};
        }
        IngressIdentity identity;
        ProjectError authError;
        bool sourceKnown = false;
        if (!authenticateIngress(db_, headers, rawBody, p.value(QStringLiteral("remoteAddress")).toString(),
                                 identity, authError, sourceKnown)) {
            const QString nonce = headers.value(QStringLiteral("nonce")).toString();
            if (sourceKnown) {
                updateHealth(db_, identity.sourceId, false, false, true, true, false, 0, 0,
                             authError.code == QStringLiteral("FORBIDDEN") ? QStringLiteral("FORBIDDEN") : QStringLiteral("UNAUTHORIZED"));
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_AUTH"), QStringLiteral("INGRESS"),
                      identity.sourceId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail({}, {}, identity.sourceId, QStringLiteral("REJECTED"), authError.code)).toJson(QJsonDocument::Compact)),
                      traceId);
            }
            Q_UNUSED(nonce);
            e = authError;
            return {};
        }
        const QString rawDigest = headersDigest(headers);
        const QString nonce = headers.value(QStringLiteral("nonce")).toString();
        const int rateLimit = envInt("FG_INGRESS_RATE_LIMIT_PER_MINUTE", kDefaultRateLimitPerMinute, 1, 1000000);
        const int rateWindow = envInt("FG_INGRESS_RATE_WINDOW_SECONDS", 60, 1, 3600);
        const int retention = envInt("FG_INGRESS_REPLAY_RETENTION_SECONDS", kDefaultReplayRetentionSeconds, 0, 86400);
        const QString nonceExpiry = ingressNow().addSecs(envInt("FG_INGRESS_TIME_WINDOW_SECONDS", kDefaultTimeWindowSeconds, 1, 3600) + retention).toString(Qt::ISODateWithMs);
        QElapsedTimer timer;
        timer.start();

        if (!batchMode) {
            if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
                ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                return {};
            }
            const NonceInsertResult nonceResult = insertNonce(db_, identity, nonce, nonceExpiry);
            if (nonceResult == NonceInsertResult::Unavailable) {
                sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
                ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                return {};
            }
            if (nonceResult == NonceInsertResult::Replay) {
                updateHealth(db_, identity.sourceId, false, false, true, true, false, 0, 0, QStringLiteral("NONCE_REPLAY"));
                const bool committed = commitOrRollback(db_);
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_AUTH"), QStringLiteral("INGRESS"),
                      identity.sourceId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail({}, {}, identity.sourceId, QStringLiteral("REJECTED"), QStringLiteral("NONCE_REPLAY"))).toJson(QJsonDocument::Compact)),
                      traceId);
                if (!committed) {
                    ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                    return {};
                }
                ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
                return {};
            }
            if (!allowRateToken(ingressRateWindows_, identity.sourceId, timer, rateLimit, rateWindow)) {
                updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0, QStringLiteral("RATE_LIMITED"));
                const bool committed = commitOrRollback(db_);
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_REJECT"), QStringLiteral("INGRESS"),
                      identity.sourceId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail({}, {}, identity.sourceId, QStringLiteral("REJECTED"), QStringLiteral("RATE_LIMITED"))).toJson(QJsonDocument::Compact)),
                      traceId);
                if (!committed) {
                    ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                    return {};
                }
                ingressErr(e, QStringLiteral("RATE_LIMITED"), QStringLiteral("source rate limit exceeded"), true);
                return {};
            }
            EnvelopeMeta meta;
            ProjectError validationError;
            if (!validateEnvelope(rawDocument.object(), identity, meta, validationError)) {
                updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0, validationError.code);
                const bool committed = commitOrRollback(db_);
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_REJECT"), QStringLiteral("INGRESS"),
                      identity.sourceId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail({}, {}, identity.sourceId, QStringLiteral("REJECTED"), validationError.code)).toJson(QJsonDocument::Compact)),
                      traceId);
                if (!committed) {
                    ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                    return {};
                }
                e = validationError;
                return {};
            }
            const QByteArray rawBytes = rawBody.toUtf8();
            const MessageResult result = acceptValidatedEnvelope(db_, identity, rawDocument.object(), meta,
                                                                   rawBytes, rawDigest, traceId, timer.elapsed());
            if (result.error.isError()) {
                if (!result.healthUpdated) {
                    updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, timer.elapsed(), result.error.code);
                }
                const bool committed = commitOrRollback(db_);
                audit(QStringLiteral("source:") + identity.sourceId,
                      QStringLiteral("INGRESS_REJECT"), QStringLiteral("INGRESS"),
                      result.receiptId.isEmpty() ? meta.messageId : result.receiptId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail(result.receiptId, meta.messageId, identity.sourceId, QStringLiteral("REJECTED"), result.error.code)).toJson(QJsonDocument::Compact)),
                      traceId);
                if (!committed) {
                    ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                    return {};
                }
                e = result.error;
                return {};
            }
            if (result.duplicate) {
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_DUPLICATE"), QStringLiteral("INGRESS"),
                      result.receiptId, QStringLiteral("SUCCESS"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail(result.receiptId, meta.messageId, identity.sourceId, QStringLiteral("DUPLICATE"), {})).toJson(QJsonDocument::Compact)),
                      traceId);
            } else {
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_ACCEPT"), QStringLiteral("INGRESS"),
                      result.receiptId, QStringLiteral("SUCCESS"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail(result.receiptId, meta.messageId, identity.sourceId, QStringLiteral("VALIDATED"), {})).toJson(QJsonDocument::Compact)),
                      traceId);
            }
            if (!commitOrRollback(db_)) {
                ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                return {};
            }
            if (!result.duplicate) {
                ProjectError normalizeError;
                normalizeIngressMessage(result.receiptId, normalizeError);
            }
            QJsonObject receiptRow;
            QJsonObject response = result.response;
            if (loadReceiptRow(db_, result.receiptId, {}, receiptRow)) {
                response.insert(QStringLiteral("processingStatus"), receiptRow.value(QStringLiteral("status")));
                response.insert(QStringLiteral("errorCode"), receiptRow.value(QStringLiteral("errorCode")));
            }
            if (!result.duplicate) {
                emitSituationEvent(rawDocument.object().value(QStringLiteral("siteId")).toString(),
                                   QStringLiteral("INGRESS_MESSAGE_ACCEPTED"), result.receiptId,
                                   QStringLiteral("low"), QStringLiteral("ingress-message-accepted"),
                                   QJsonObject{{QStringLiteral("sourceId"), identity.sourceId},
                                               {QStringLiteral("messageId"), rawDocument.object().value(QStringLiteral("messageId")).toString()},
                                               {QStringLiteral("messageKind"), rawDocument.object().value(QStringLiteral("messageKind")).toString()},
                                               {QStringLiteral("areaId"), rawDocument.object().value(QStringLiteral("areaId")).toString()},
                                               {QStringLiteral("processingStatus"), response.value(QStringLiteral("processingStatus"))}});
            }
            return response;
        }

        QJsonArray messages;
        ProjectError batchError;
        if (!hasBatchShape(rawDocument.object(), messages, batchError)) {
            e = batchError;
            return {};
        }
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
            return {};
        }
        const NonceInsertResult nonceResult = insertNonce(db_, identity, nonce, nonceExpiry);
        if (nonceResult == NonceInsertResult::Unavailable) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
            return {};
        }
        if (nonceResult == NonceInsertResult::Replay) {
            updateHealth(db_, identity.sourceId, false, false, true, true, false, 0, 0, QStringLiteral("NONCE_REPLAY"));
            const bool committed = commitOrRollback(db_);
            audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_AUTH"), QStringLiteral("INGRESS"),
                  identity.sourceId, QStringLiteral("DENIED"),
                  QString::fromUtf8(QJsonDocument(safeAuditDetail({}, {}, identity.sourceId, QStringLiteral("REJECTED"), QStringLiteral("NONCE_REPLAY"))).toJson(QJsonDocument::Compact)),
                  traceId);
            if (!committed) {
                ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                return {};
            }
            ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
            return {};
        }
        if (!commitOrRollback(db_)) {
            ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
            return {};
        }
        QJsonArray results;
        for (qsizetype index = 0; index < messages.size(); ++index) {
            QJsonObject itemResult;
            const QJsonValue itemValue = messages.at(index);
            if (!itemValue.isObject()) {
                itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                         {QStringLiteral("messageId"), QString()},
                                         {QStringLiteral("status"), QStringLiteral("REJECTED")},
                                         {QStringLiteral("errorCode"), QStringLiteral("BAD_REQUEST")}};
                results.append(itemResult);
                updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0, QStringLiteral("BAD_REQUEST"));
                continue;
            }
            const QJsonObject envelope = itemValue.toObject();
            const QString candidateMessageId = envelope.value(QStringLiteral("messageId")).toString();
            const QString safeMessageId = envelope.value(QStringLiteral("messageId")).isString()
                && safeId(candidateMessageId) ? candidateMessageId : QString();
            if (!allowRateToken(ingressRateWindows_, identity.sourceId, timer, rateLimit, rateWindow)) {
                itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                         {QStringLiteral("messageId"), safeMessageId},
                                         {QStringLiteral("status"), QStringLiteral("REJECTED")},
                                         {QStringLiteral("errorCode"), QStringLiteral("RATE_LIMITED")}};
                results.append(itemResult);
                updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0, QStringLiteral("RATE_LIMITED"));
                continue;
            }
            EnvelopeMeta meta;
            ProjectError validationError;
            if (!validateEnvelope(envelope, identity, meta, validationError)) {
                itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                         {QStringLiteral("messageId"), safeMessageId},
                                         {QStringLiteral("status"), QStringLiteral("REJECTED")},
                                         {QStringLiteral("errorCode"), validationError.code}};
                results.append(itemResult);
                updateHealth(db_, identity.sourceId, false, false, validationError.code == QStringLiteral("UNAUTHORIZED"),
                             true, false, 0, 0, validationError.code);
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_REJECT"), QStringLiteral("INGRESS"),
                      meta.messageId.isEmpty() ? identity.sourceId : meta.messageId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail({}, meta.messageId, identity.sourceId, QStringLiteral("REJECTED"), validationError.code)).toJson(QJsonDocument::Compact)),
                      traceId);
                continue;
            }
            if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
                itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                         {QStringLiteral("messageId"), meta.messageId},
                                         {QStringLiteral("status"), QStringLiteral("REJECTED")},
                                         {QStringLiteral("errorCode"), QStringLiteral("UNAVAILABLE")}};
                results.append(itemResult);
                updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0, QStringLiteral("UNAVAILABLE"));
                continue;
            }
            const QByteArray itemBytes = QJsonDocument(envelope).toJson(QJsonDocument::Compact);
            const MessageResult messageResult = acceptValidatedEnvelope(
                db_, identity, envelope, meta, itemBytes, rawDigest, traceId, timer.elapsed());
            if (messageResult.error.isError()) {
                if (!messageResult.healthUpdated) {
                    updateHealth(db_, identity.sourceId, false, false, false, true, false, 0,
                                 timer.elapsed(), messageResult.error.code);
                }
                const bool committed = commitOrRollback(db_);
                itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                         {QStringLiteral("messageId"), meta.messageId},
                                         {QStringLiteral("status"), QStringLiteral("REJECTED")},
                                         {QStringLiteral("errorCode"), committed
                                             ? messageResult.error.code : QStringLiteral("UNAVAILABLE")}};
                if (!committed) {
                    updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0,
                                 QStringLiteral("UNAVAILABLE"));
                }
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_REJECT"), QStringLiteral("INGRESS"),
                      messageResult.receiptId.isEmpty() ? meta.messageId : messageResult.receiptId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail(messageResult.receiptId, meta.messageId, identity.sourceId, QStringLiteral("REJECTED"),
                                                                       committed ? messageResult.error.code : QStringLiteral("UNAVAILABLE"))).toJson(QJsonDocument::Compact)),
                      traceId);
                results.append(itemResult);
                continue;
            }
            if (!commitOrRollback(db_)) {
                itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                         {QStringLiteral("messageId"), meta.messageId},
                                         {QStringLiteral("status"), QStringLiteral("REJECTED")},
                                         {QStringLiteral("errorCode"), QStringLiteral("UNAVAILABLE")}};
                updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0,
                             QStringLiteral("UNAVAILABLE"));
                results.append(itemResult);
                continue;
            }
            if (!messageResult.duplicate) {
                ProjectError normalizeError;
                normalizeIngressMessage(messageResult.receiptId, normalizeError);
            }
            QJsonObject receiptRow;
            const bool hasReceiptRow = loadReceiptRow(db_, messageResult.receiptId, {}, receiptRow);
            const QJsonValue processingStatus = hasReceiptRow
                ? receiptRow.value(QStringLiteral("status")) : QJsonValue(QStringLiteral("UNKNOWN"));
            const QJsonValue processingError = hasReceiptRow
                ? receiptRow.value(QStringLiteral("errorCode")) : QJsonValue(QJsonValue::Null);
            itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                     {QStringLiteral("messageId"), meta.messageId},
                                     {QStringLiteral("receiptId"), messageResult.receiptId},
                                     {QStringLiteral("status"), messageResult.duplicate ? QStringLiteral("DUPLICATE") : QStringLiteral("ACCEPTED")},
                                     {QStringLiteral("duplicate"), messageResult.duplicate},
                                     {QStringLiteral("processingStatus"), processingStatus},
                                     {QStringLiteral("errorCode"), processingError}};
            results.append(itemResult);
            audit(QStringLiteral("source:") + identity.sourceId,
                  messageResult.duplicate ? QStringLiteral("INGRESS_DUPLICATE") : QStringLiteral("INGRESS_ACCEPT"),
                  QStringLiteral("INGRESS"), messageResult.receiptId, QStringLiteral("SUCCESS"),
                  QString::fromUtf8(QJsonDocument(safeAuditDetail(messageResult.receiptId, meta.messageId, identity.sourceId,
                                                                   messageResult.duplicate ? QStringLiteral("DUPLICATE") : processingStatus.toString(), {})).toJson(QJsonDocument::Compact)),
                  traceId);
            if (!messageResult.duplicate) {
                emitSituationEvent(envelope.value(QStringLiteral("siteId")).toString(),
                                   QStringLiteral("INGRESS_MESSAGE_ACCEPTED"), messageResult.receiptId,
                                   QStringLiteral("low"), QStringLiteral("ingress-batch-item-accepted"),
                                   QJsonObject{{QStringLiteral("sourceId"), identity.sourceId},
                                               {QStringLiteral("messageId"), meta.messageId},
                                               {QStringLiteral("areaId"), envelope.value(QStringLiteral("areaId")).toString()},
                                               {QStringLiteral("processingStatus"), processingStatus}});
            }
        }
        return QJsonObject{{QStringLiteral("results"), results}};
    }

    if (method == QStringLiteral("ingress.receipt.get")) {
        const QString receiptId = p.value(QStringLiteral("receiptId")).toString();
        if (!safeId(receiptId)) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("receiptId is required"));
            return {};
        }
        QString sourceId;
        if (p.contains(QStringLiteral("requesterUserId"))) {
            const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
            if (!isRoot(requester)) {
                ingressErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("source credential or root is required"));
                return {};
            }
        } else {
            IngressIdentity identity;
            ProjectError authError;
            bool sourceKnown = false;
            if (!authenticateIngress(db_, headers, {}, p.value(QStringLiteral("remoteAddress")).toString(),
                                     identity, authError, sourceKnown)) {
                e = authError;
                return {};
            }
            sourceId = identity.sourceId;
        }
        QJsonObject row;
        if (!loadReceiptRow(db_, receiptId, sourceId, row)) {
            ingressErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("receipt not found"));
            return {};
        }
        return row;
    }

    ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown ingress method"));
    return {};
}

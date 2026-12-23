// Internal implementation helpers (module-private).
#pragma once

#include "data_store.h"
#include "crypto.h"

#include <QDateTime>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QVariant>
#include <QUuid>

#include <algorithm>
#include <cmath>

namespace factoryguard::data_internal::sources {


inline bool prepare(sqlite3* db, const QString& sql, sqlite3_stmt** stmt, QString* error) {
    if (sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, stmt, nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(db));
        return false;
    }
    return true;
}

inline QString text(sqlite3_stmt* stmt, int col) {
    const auto* value = sqlite3_column_text(stmt, col);
    return value ? QString::fromUtf8(reinterpret_cast<const char*>(value)) : QString();
}

inline qint64 integer(sqlite3_stmt* stmt, int col) {
    return sqlite3_column_int64(stmt, col);
}

inline void sourceErr(ProjectError& e, const QString& code, const QString& message, bool retryable = false) {
    e.code = code;
    e.message = message;
    e.retryable = retryable;
}

inline bool safeIdentifier(const QString& value, int minLength = 1, int maxLength = 128) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._:-]{0,127}$"));
    return value.size() >= minLength && value.size() <= maxLength && pattern.match(value).hasMatch();
}

inline bool sourceTypeCode(const QString& value) {
    static const QRegularExpression pattern(QStringLiteral("^[a-z0-9](?:[a-z0-9_]{0,62}[a-z0-9])?$"));
    return value.size() >= 2 && value.size() <= 64 && pattern.match(value).hasMatch();
}

inline bool pointCode(const QString& value) {
    return sourceTypeCode(value);
}

inline bool extensionKey(const QString& value) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z][A-Za-z0-9_]{1,63}$"));
    return pattern.match(value).hasMatch();
}

inline bool hasControlCharacters(const QString& value) {
    return std::any_of(value.cbegin(), value.cend(), [](QChar character) {
        const ushort code = character.unicode();
        return code < 0x20 || code == 0x7f;
    });
}

inline bool safeUnit(const QString& value) {
    if (value.isEmpty() || value.size() > 32 || hasControlCharacters(value)
        || value.trimmed() != value || value.startsWith('/')) {
        return false;
    }
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9%µ°Ω][A-Za-z0-9%µ°Ω./^_-]{0,31}$"));
    return pattern.match(value).hasMatch();
}

inline bool safeManifestText(const QString& value, int maxLength) {
    if (value.size() > maxLength || hasControlCharacters(value)) return false;
    const QString lowered = value.toLower();
    for (const QString& token : {
             QStringLiteral("<"), QStringLiteral(">"), QStringLiteral("://"),
             QStringLiteral("javascript:"), QStringLiteral("file:"),
             QStringLiteral("onerror="), QStringLiteral("onload="),
             QStringLiteral("../"), QStringLiteral("..\\"), QStringLiteral(".so"),
             QStringLiteral(".dll"), QStringLiteral(".dylib"), QStringLiteral(".sock"),
             QStringLiteral("$( "), QStringLiteral("$("), QStringLiteral("`"),
             QStringLiteral("#include"), QStringLiteral("system("), QStringLiteral("exec("),
             QStringLiteral("popen("), QStringLiteral("std::"), QStringLiteral("/etc/"),
             QStringLiteral("/proc/"), QStringLiteral("/sys/"), QStringLiteral("/run/"),
             QStringLiteral("/tmp/"), QStringLiteral("pragma "), QStringLiteral("select "),
             QStringLiteral("insert "), QStringLiteral("update "), QStringLiteral("delete "),
             QStringLiteral("drop "), QStringLiteral("alter "), QStringLiteral("union ")}) {
        if (lowered.contains(token)) return false;
    }
    if (value.startsWith('/') || value.startsWith('\\')) return false;
    return true;
}


bool finiteNumber(const QJsonValue& value, double& out);

inline bool metadataKeySafe(const QString& key) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z][A-Za-z0-9_.-]{0,63}$"));
    if (!pattern.match(key).hasMatch()) return false;
    QString normalized = key.toLower();
    normalized.remove('_');
    normalized.remove('-');
    normalized.remove('.');
    for (const QString& token : {
             QStringLiteral("secret"), QStringLiteral("password"), QStringLiteral("passwd"),
             QStringLiteral("token"), QStringLiteral("credential"), QStringLiteral("apikey"),
             QStringLiteral("privatekey"), QStringLiteral("authorization"), QStringLiteral("cookie")}) {
        if (normalized.contains(token)) return false;
    }
    return true;
}

inline bool validateMetadataValue(const QJsonValue& value, int depth, ProjectError& e) {
    if (depth > 4) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("metadata nesting is too deep"));
        return false;
    }
    if (value.isString()) {
        if (value.toString().size() > 512 || !safeManifestText(value.toString(), 512)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("metadata contains unsafe text"));
            return false;
        }
        return true;
    }
    if (value.isDouble()) {
        double number = 0;
        if (!finiteNumber(value, number)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("metadata contains a non-finite number"));
            return false;
        }
        return true;
    }
    if (value.isBool() || value.isNull()) return true;
    if (value.isArray()) {
        const QJsonArray array = value.toArray();
        if (array.size() > 100) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("metadata array is too large"));
            return false;
        }
        for (const QJsonValue& item : array) {
            if (!validateMetadataValue(item, depth + 1, e)) return false;
        }
        return true;
    }
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        if (object.size() > 50) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("metadata object is too large"));
            return false;
        }
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (!metadataKeySafe(it.key())) {
                sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("metadata contains a sensitive or invalid field"));
                return false;
            }
            if (!validateMetadataValue(it.value(), depth + 1, e)) return false;
        }
        return true;
    }
    sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("metadata contains an unsupported value type"));
    return false;
}

inline bool validateSourceMetadata(const QJsonObject& metadata, ProjectError& e) {
    if (metadata.size() > 50) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("metadata is too large"));
        return false;
    }
    const QByteArray encoded = QJsonDocument(metadata).toJson(QJsonDocument::Compact);
    if (encoded.size() > 8192) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("metadata is too large"));
        return false;
    }
    return validateMetadataValue(metadata, 0, e);
}

inline bool rejectUnknownSourceFields(const QJsonObject& object, const QSet<QString>& allowed,
                               ProjectError& e) {
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (!allowed.contains(it.key())) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("request contains an unsupported field"));
            return false;
        }
    }
    return true;
}

inline QString effectiveCredentialStatus(sqlite3* db, const QString& sourceId, const QString& storedStatus) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT enabled FROM source WHERE id=?", -1, &stmt, nullptr) != SQLITE_OK) {
        return storedStatus;
    }
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    bool sourceEnabled = true;
    if (sqlite3_step(stmt) == SQLITE_ROW) sourceEnabled = sqlite3_column_int(stmt, 0) == 1;
    sqlite3_finalize(stmt);
    if (!sourceEnabled) return QStringLiteral("DISABLED");

    const QString now = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    stmt = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT COUNT(*) FROM source_credential WHERE source_id=? AND status='ACTIVE' "
            "AND (expires_at IS NULL OR expires_at>?)", -1, &stmt, nullptr) != SQLITE_OK) {
        return storedStatus;
    }
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, now.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    int activeUnexpired = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) activeUnexpired = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    if (activeUnexpired > 0) return QStringLiteral("ACTIVE");

    stmt = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT status,expires_at FROM source_credential WHERE source_id=? "
            "ORDER BY CASE status WHEN 'ACTIVE' THEN 0 WHEN 'DISABLED' THEN 1 ELSE 2 END, created_at DESC LIMIT 1",
            -1, &stmt, nullptr) != SQLITE_OK) {
        return storedStatus;
    }
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    QString effective = QStringLiteral("NONE");
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const QString status = text(stmt, 0);
        if (status == QStringLiteral("ACTIVE")) {
            effective = QStringLiteral("EXPIRED");
        } else if (status == QStringLiteral("REVOKED")) {
            effective = QStringLiteral("REVOKED");
        } else {
            effective = QStringLiteral("DISABLED");
        }
    }
    sqlite3_finalize(stmt);
    return effective;
}

inline bool finiteNumber(const QJsonValue& value, double& out) {
    if (!value.isDouble()) return false;
    out = value.toDouble();
    return std::isfinite(out);
}

inline bool integerNumber(const QJsonValue& value, qint64& out) {
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    if (!std::isfinite(number) || std::floor(number) != number
        || number < -9007199254740992.0 || number > 9007199254740992.0) {
        return false;
    }
    out = static_cast<qint64>(number);
    return true;
}

inline bool validateValueSchema(const QJsonObject& schema, const QString& label, ProjectError& e,
                         bool requireLengthOrRange = true) {
    static const QSet<QString> allowed{
        QStringLiteral("dataType"), QStringLiteral("unit"), QStringLiteral("minimum"),
        QStringLiteral("maximum"), QStringLiteral("maxLength"), QStringLiteral("enumValues")
    };
    for (auto it = schema.begin(); it != schema.end(); ++it) {
        if (!allowed.contains(it.key())) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), label + QStringLiteral(" contains an unsupported field"));
            return false;
        }
    }
    const QString dataType = schema.value(QStringLiteral("dataType")).toString();
    if (dataType != QStringLiteral("number") && dataType != QStringLiteral("integer")
        && dataType != QStringLiteral("boolean") && dataType != QStringLiteral("string")) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), label + QStringLiteral(" has an invalid dataType"));
        return false;
    }
    const bool numeric = dataType == QStringLiteral("number") || dataType == QStringLiteral("integer");
    if (numeric) {
        if (schema.contains(QStringLiteral("maxLength")) || schema.contains(QStringLiteral("enumValues"))
            || schema.contains(QStringLiteral("minimum")) == false
            || schema.contains(QStringLiteral("maximum")) == false) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), label + QStringLiteral(" numeric range is invalid"));
            return false;
        }
        double minimum = 0;
        double maximum = 0;
        const QString unit = schema.value(QStringLiteral("unit")).toString();
        if (!schema.contains(QStringLiteral("unit")) || !schema.value(QStringLiteral("unit")).isString()
            || !safeUnit(unit)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), label + QStringLiteral(" unit is invalid"));
            return false;
        }
        if (!finiteNumber(schema.value(QStringLiteral("minimum")), minimum)
            || !finiteNumber(schema.value(QStringLiteral("maximum")), maximum)
            || minimum > maximum) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), label + QStringLiteral(" range is invalid"));
            return false;
        }
        if (dataType == QStringLiteral("integer")
            && (std::floor(minimum) != minimum || std::floor(maximum) != maximum)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), label + QStringLiteral(" integer range is invalid"));
            return false;
        }
        return true;
    }
    if (schema.contains(QStringLiteral("minimum")) || schema.contains(QStringLiteral("maximum"))) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), label + QStringLiteral(" non-numeric range is invalid"));
        return false;
    }
    if (dataType == QStringLiteral("boolean")) {
        if (schema.contains(QStringLiteral("unit")) || schema.contains(QStringLiteral("maxLength"))
            || schema.contains(QStringLiteral("enumValues"))) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), label + QStringLiteral(" boolean schema is invalid"));
            return false;
        }
        return true;
    }
    if (requireLengthOrRange) {
        qint64 maxLength = 0;
        if (!schema.contains(QStringLiteral("maxLength"))
            || !integerNumber(schema.value(QStringLiteral("maxLength")), maxLength)
            || maxLength < 1 || maxLength > 1024) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), label + QStringLiteral(" maxLength is invalid"));
            return false;
        }
        if (schema.contains(QStringLiteral("unit"))
            && (!schema.value(QStringLiteral("unit")).isString()
                || (!schema.value(QStringLiteral("unit")).toString().isEmpty()
                    && !safeUnit(schema.value(QStringLiteral("unit")).toString())))) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), label + QStringLiteral(" unit is invalid"));
            return false;
        }
        if (schema.contains(QStringLiteral("enumValues"))) {
            if (!schema.value(QStringLiteral("enumValues")).isArray()) {
                sourceErr(e, QStringLiteral("VALIDATION_FAILED"), label + QStringLiteral(" enumValues must be an array"));
                return false;
            }
            QSet<QString> seen;
            for (const QJsonValue& value : schema.value(QStringLiteral("enumValues")).toArray()) {
                if (!value.isString() || value.toString().size() > maxLength
                    || value.toString().isEmpty() || seen.contains(value.toString())) {
                    sourceErr(e, QStringLiteral("VALIDATION_FAILED"), label + QStringLiteral(" enumValues is invalid"));
                    return false;
                }
                seen.insert(value.toString());
            }
        }
    }
    return true;
}

inline QJsonObject capabilityArrayToObject(const QJsonObject& manifest) {
    QJsonObject out = manifest;
    return out;
}

inline bool validateManifest(const QJsonObject& manifest, ProjectError& e) {
    static const QSet<QString> allowed{
        QStringLiteral("sourceType"), QStringLiteral("version"), QStringLiteral("displayName"),
        QStringLiteral("capabilities"), QStringLiteral("points"), QStringLiteral("eventMappings"),
        QStringLiteral("defaultRules"), QStringLiteral("display"), QStringLiteral("extensions")
    };
    if (manifest.size() > 64 * 1024) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("manifest is too large"));
        return false;
    }
    for (auto it = manifest.begin(); it != manifest.end(); ++it) {
        if (!allowed.contains(it.key())) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("manifest contains an unsupported top-level field"));
            return false;
        }
    }
    for (const QString& key : {"sourceType", "displayName", "capabilities", "points", "eventMappings",
                               "defaultRules", "display", "extensions"}) {
        if (!manifest.contains(key)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("manifest is missing ") + key);
            return false;
        }
    }
    if (!manifest.value(QStringLiteral("version")).isDouble()) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("version must be a positive integer"));
        return false;
    }
    qint64 version = 0;
    if (!integerNumber(manifest.value(QStringLiteral("version")), version) || version < 1) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("version must be a positive integer"));
        return false;
    }
    const QString sourceType = manifest.value(QStringLiteral("sourceType")).toString();
    if (!sourceTypeCode(sourceType)) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("sourceType is invalid"));
        return false;
    }
    const QString displayName = manifest.value(QStringLiteral("displayName")).toString();
    if (displayName.isEmpty() || !safeManifestText(displayName, 64)) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("displayName is invalid"));
        return false;
    }
    static const QSet<QString> allowedCapabilities{
        QStringLiteral("telemetry"), QStringLiteral("event"), QStringLiteral("heartbeat"),
        QStringLiteral("status"), QStringLiteral("alarm"), QStringLiteral("manual")
    };
    if (!manifest.value(QStringLiteral("capabilities")).isArray()
        || manifest.value(QStringLiteral("capabilities")).toArray().isEmpty()) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("capabilities must be a non-empty array"));
        return false;
    }
    QSet<QString> capabilities;
    for (const QJsonValue& value : manifest.value(QStringLiteral("capabilities")).toArray()) {
        if (!value.isString() || !allowedCapabilities.contains(value.toString())
            || capabilities.contains(value.toString())) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("capabilities contains an invalid value"));
            return false;
        }
        capabilities.insert(value.toString());
    }
    if (!manifest.value(QStringLiteral("points")).isArray()
        || manifest.value(QStringLiteral("points")).toArray().size() > 100
        || !manifest.value(QStringLiteral("eventMappings")).isArray()
        || manifest.value(QStringLiteral("eventMappings")).toArray().size() > 100
        || !manifest.value(QStringLiteral("defaultRules")).isArray()
        || !manifest.value(QStringLiteral("extensions")).isObject()
        || !manifest.value(QStringLiteral("display")).isObject()) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("manifest collections are invalid"));
        return false;
    }
    const QJsonArray points = manifest.value(QStringLiteral("points")).toArray();
    if (capabilities.contains(QStringLiteral("telemetry")) && points.isEmpty()) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry source types require at least one point"));
        return false;
    }
    QSet<QString> pointCodes;
    for (const QJsonValue& value : points) {
        if (!value.isObject()) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("point must be an object"));
            return false;
        }
        const QJsonObject point = value.toObject();
        static const QSet<QString> allowedPoint{
            QStringLiteral("code"), QStringLiteral("displayName"), QStringLiteral("dataType"),
            QStringLiteral("unit"), QStringLiteral("minimum"), QStringLiteral("maximum"),
            QStringLiteral("maxLength"), QStringLiteral("enumValues")
        };
        for (auto it = point.begin(); it != point.end(); ++it) {
            if (!allowedPoint.contains(it.key())) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("point contains an unsupported field"));
                return false;
            }
        }
        const QString code = point.value(QStringLiteral("code")).toString();
        if (!pointCode(code) || pointCodes.contains(code)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("point code is invalid or duplicated"));
            return false;
        }
        pointCodes.insert(code);
        if (!safeManifestText(point.value(QStringLiteral("displayName")).toString(), 64)
            || point.value(QStringLiteral("displayName")).toString().isEmpty()) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("point displayName is invalid"));
            return false;
        }
        QJsonObject pointValueSchema = point;
        pointValueSchema.remove(QStringLiteral("code"));
        pointValueSchema.remove(QStringLiteral("displayName"));
        if (!validateValueSchema(pointValueSchema, QStringLiteral("point"), e, true)) return false;
    }
    const QJsonArray mappings = manifest.value(QStringLiteral("eventMappings")).toArray();
    if (capabilities.contains(QStringLiteral("event")) && mappings.isEmpty()) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("event source types require at least one eventMapping"));
        return false;
    }
    QSet<QString> eventTypes;
    for (const QJsonValue& value : mappings) {
        if (!value.isObject()) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("event mapping must be an object"));
            return false;
        }
        const QJsonObject mapping = value.toObject();
        static const QSet<QString> allowedMapping{
            QStringLiteral("eventType"), QStringLiteral("defaultSeverity"), QStringLiteral("attributes")
        };
        for (auto it = mapping.begin(); it != mapping.end(); ++it) {
            if (!allowedMapping.contains(it.key())) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("event mapping contains an unsupported field"));
                return false;
            }
        }
        const QString eventType = mapping.value(QStringLiteral("eventType")).toString();
        if (!sourceTypeCode(eventType) || eventTypes.contains(eventType)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("eventType is invalid or duplicated"));
            return false;
        }
        eventTypes.insert(eventType);
        const QString severity = mapping.value(QStringLiteral("defaultSeverity")).toString();
        if (severity != QStringLiteral("low") && severity != QStringLiteral("medium")
            && severity != QStringLiteral("high") && severity != QStringLiteral("critical")) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("defaultSeverity is invalid"));
            return false;
        }
        if (mapping.contains(QStringLiteral("attributes"))) {
            if (!mapping.value(QStringLiteral("attributes")).isObject()
                || mapping.value(QStringLiteral("attributes")).toObject().size() > 50) {
                sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("event attributes schema is invalid"));
                return false;
            }
            const QJsonObject attributeSchema = mapping.value(QStringLiteral("attributes")).toObject();
            for (auto it = attributeSchema.begin(); it != attributeSchema.end(); ++it) {
                if (!extensionKey(it.key()) || !it.value().isObject()
                    || !validateValueSchema(it.value().toObject(), QStringLiteral("event attribute"), e, true)) {
                    return false;
                }
            }
        }
    }
    const QJsonArray rules = manifest.value(QStringLiteral("defaultRules")).toArray();
    if (rules.size() > 100) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("defaultRules is too large"));
        return false;
    }
    static const QSet<QString> allowedRuleFields{
        QStringLiteral("templateId"), QStringLiteral("name"), QStringLiteral("pointCode"),
        QStringLiteral("operator"), QStringLiteral("threshold"), QStringLiteral("durationSeconds"),
        QStringLiteral("severity"), QStringLiteral("eventType"), QStringLiteral("description"),
        QStringLiteral("enabled"), QStringLiteral("cooldownSeconds")
    };
    for (const QJsonValue& value : rules) {
        if (!value.isObject()) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("defaultRules must contain objects"));
            return false;
        }
        const QJsonObject rule = value.toObject();
        for (auto it = rule.begin(); it != rule.end(); ++it) {
            if (!allowedRuleFields.contains(it.key())) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("defaultRule contains an unsupported field"));
                return false;
            }
            if (it.value().isString() && !safeManifestText(it.value().toString(), 256)) {
                sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("defaultRule contains unsafe text"));
                return false;
            }
        }
        if (rule.contains(QStringLiteral("operator"))) {
            const QString op = rule.value(QStringLiteral("operator")).toString();
            if (op != QStringLiteral(">") && op != QStringLiteral(">=") && op != QStringLiteral("<")
                && op != QStringLiteral("<=") && op != QStringLiteral("==") && op != QStringLiteral("!=")) {
                sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("defaultRule operator is invalid"));
                return false;
            }
        }
    }
    const QJsonObject display = manifest.value(QStringLiteral("display")).toObject();
    static const QSet<QString> allowedDisplay{
        QStringLiteral("category"), QStringLiteral("order"), QStringLiteral("icon"), QStringLiteral("color")
    };
    for (auto it = display.begin(); it != display.end(); ++it) {
        if (!allowedDisplay.contains(it.key())) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("display contains an unsupported field"));
            return false;
        }
        if (it.key() == QStringLiteral("order")) {
            qint64 order = 0;
            if (!integerNumber(it.value(), order) || order < -10000 || order > 10000) {
                sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("display.order is invalid"));
                return false;
            }
        } else if (it.key() == QStringLiteral("color")) {
            static const QRegularExpression color(QStringLiteral("^#[0-9A-Fa-f]{6}$"));
            if (!it.value().isString() || !color.match(it.value().toString()).hasMatch()) {
                sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("display.color is invalid"));
                return false;
            }
        } else if (!it.value().isString() || !safeManifestText(it.value().toString(), 64)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("display metadata is invalid"));
            return false;
        }
    }
    const QJsonObject extensions = manifest.value(QStringLiteral("extensions")).toObject();
    if (extensions.size() > 100) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("extensions is too large"));
        return false;
    }
    static const QSet<QString> reservedNames{
        QStringLiteral("schemaVersion"), QStringLiteral("messageId"), QStringLiteral("messageKind"),
        QStringLiteral("sourceId"), QStringLiteral("sourceType"), QStringLiteral("sourceTypeVersion"),
        QStringLiteral("siteId"), QStringLiteral("areaId"), QStringLiteral("observedAt"),
        QStringLiteral("sequence"), QStringLiteral("payload"), QStringLiteral("extensions"),
        QStringLiteral("requesterUserId"), QStringLiteral("permissions"), QStringLiteral("isRoot")
    };
    for (auto it = extensions.begin(); it != extensions.end(); ++it) {
        if (!extensionKey(it.key()) || reservedNames.contains(it.key()) || !it.value().isObject()
            || !validateValueSchema(it.value().toObject(), QStringLiteral("extension"), e, true)) {
            if (!e.isError()) sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("extension schema is invalid"));
            return false;
        }
    }
    const QByteArray encoded = QJsonDocument(manifest).toJson(QJsonDocument::Compact);
    if (encoded.size() > 64 * 1024) {
        sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("manifest exceeds 64 KiB"));
        return false;
    }
    return true;
}

struct SourceTypeRow {
    QString sourceType;
    int version = 0;
    QString displayName;
    QJsonArray capabilities;
    QJsonObject manifest;
    QString checksum;
};

inline bool loadSourceType(sqlite3* db, const QString& sourceType, int version, SourceTypeRow& row, ProjectError& e) {
    sqlite3_stmt* stmt = nullptr;
    QString sql = QStringLiteral(
        "SELECT source_type,version,display_name,capabilities_json,manifest_json,checksum "
        "FROM source_type_version WHERE source_type=?");
    if (version > 0) sql += QStringLiteral(" AND version=?");
    sql += QStringLiteral(" ORDER BY version DESC LIMIT 1");
    if (!prepare(db, sql, &stmt, nullptr)) {
        sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source type query failed"));
        return false;
    }
    sqlite3_bind_text(stmt, 1, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (version > 0) sqlite3_bind_int(stmt, 2, version);
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        sourceErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("source type version not found"));
        return false;
    }
    row.sourceType = text(stmt, 0);
    row.version = static_cast<int>(integer(stmt, 1));
    row.displayName = text(stmt, 2);
    row.capabilities = QJsonDocument::fromJson(text(stmt, 3).toUtf8()).array();
    row.manifest = QJsonDocument::fromJson(text(stmt, 4).toUtf8()).object();
    row.checksum = text(stmt, 5);
    sqlite3_finalize(stmt);
    if (row.manifest.isEmpty()) {
        sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source type manifest is unavailable"));
        return false;
    }
    return true;
}

bool sourceVisible(DataStore&, const QString& requester, const QString& siteId, ProjectError& e);

inline QJsonObject parseObjectColumn(const QString& value) {
    return QJsonDocument::fromJson(value.toUtf8()).object();
}

inline QJsonObject credentialSummary(const QJsonObject& row, bool includeSource = false) {
    QJsonObject out{
        {QStringLiteral("credentialId"), row.value(QStringLiteral("id")).toString()},
        {QStringLiteral("hasSecret"), true},
        {QStringLiteral("status"), row.value(QStringLiteral("status")).toString()},
        {QStringLiteral("expiresAt"), row.value(QStringLiteral("expiresAt"))},
        {QStringLiteral("allowedCidrs"), row.value(QStringLiteral("allowedCidrs"))},
        {QStringLiteral("mtlsFingerprint"), row.value(QStringLiteral("mtlsFingerprint"))},
        {QStringLiteral("createdAt"), row.value(QStringLiteral("createdAt")).toString()},
        {QStringLiteral("updatedAt"), row.value(QStringLiteral("updatedAt")).toString()},
        {QStringLiteral("disabledAt"), row.value(QStringLiteral("disabledAt"))}
    };
    if (includeSource) out.insert(QStringLiteral("sourceId"), row.value(QStringLiteral("sourceId")).toString());
    return out;
}

inline QJsonObject latestCredentialSummary(sqlite3* db, const QString& sourceId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT id,source_id,status,expires_at,allowed_cidrs_json,mtls_fingerprint,created_at,updated_at,disabled_at "
            "FROM source_credential WHERE source_id=? ORDER BY CASE status WHEN 'ACTIVE' THEN 0 ELSE 1 END, created_at DESC LIMIT 1",
            -1, &stmt, nullptr) != SQLITE_OK) {
        return {};
    }
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    QJsonObject summary;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const auto value = [&](int col) -> QJsonValue {
            if (sqlite3_column_type(stmt, col) == SQLITE_NULL) return QJsonValue(QJsonValue::Null);
            return QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, col)));
        };
        QJsonObject row{{QStringLiteral("id"), value(0)},
                        {QStringLiteral("sourceId"), value(1)},
                        {QStringLiteral("status"), value(2)},
                        {QStringLiteral("expiresAt"), value(3)},
                        {QStringLiteral("allowedCidrs"), QJsonDocument::fromJson(text(stmt, 4).toUtf8()).array()},
                        {QStringLiteral("mtlsFingerprint"), value(5)},
                        {QStringLiteral("createdAt"), value(6)},
                        {QStringLiteral("updatedAt"), value(7)},
                        {QStringLiteral("disabledAt"), value(8)}};
        summary = credentialSummary(row);
    }
    sqlite3_finalize(stmt);
    return summary;
}

inline QJsonArray pointsForSource(sqlite3* db, const QString& sourceId) {
    QJsonArray points;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT id,code,display_name,data_type,unit,minimum,maximum,max_length,enum_values_json "
            "FROM source_point WHERE source_id=? ORDER BY code", -1, &stmt, nullptr) != SQLITE_OK) {
        return points;
    }
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        QJsonObject point{{QStringLiteral("id"), QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)))},
                          {QStringLiteral("code"), QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)))},
                          {QStringLiteral("displayName"), QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2)))},
                          {QStringLiteral("dataType"), QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 3)))}};
        if (sqlite3_column_type(stmt, 4) != SQLITE_NULL) point.insert(QStringLiteral("unit"), QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4))));
        if (sqlite3_column_type(stmt, 5) != SQLITE_NULL) point.insert(QStringLiteral("minimum"), sqlite3_column_double(stmt, 5));
        if (sqlite3_column_type(stmt, 6) != SQLITE_NULL) point.insert(QStringLiteral("maximum"), sqlite3_column_double(stmt, 6));
        if (sqlite3_column_type(stmt, 7) != SQLITE_NULL) point.insert(QStringLiteral("maxLength"), sqlite3_column_int64(stmt, 7));
        point.insert(QStringLiteral("enumValues"), QJsonDocument::fromJson(text(stmt, 8).toUtf8()).array());
        points.append(point);
    }
    sqlite3_finalize(stmt);
    return points;
}

inline QJsonObject healthSummary(sqlite3* db, const QString& sourceId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT last_seen_at,last_sequence,sequence_gap_count,accepted_messages,duplicate_messages,"
            "rejected_messages,auth_failures,processing_failures,average_ingress_latency,"
            "average_normalize_latency,oldest_pending_message_age,credential_status,last_error_code,updated_at "
            "FROM source_health WHERE source_id=?", -1, &stmt, nullptr) != SQLITE_OK) return {};
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    QJsonObject out;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const auto str = [&](int col) -> QJsonValue {
            if (sqlite3_column_type(stmt, col) == SQLITE_NULL) return QJsonValue(QJsonValue::Null);
            return QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, col)));
        };
        qint64 oldestAge = sqlite3_column_int64(stmt, 10);
        sqlite3_stmt* oldest = nullptr;
        if (sqlite3_prepare_v2(db,
                "SELECT MIN(received_at) FROM ingress_message WHERE source_id=? AND status IN ('RECEIVED','VALIDATED','RETRYING')",
                -1, &oldest, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(oldest, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(oldest) == SQLITE_ROW && sqlite3_column_text(oldest, 0)) {
                const QDateTime first = QDateTime::fromString(
                    QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(oldest, 0))), Qt::ISODateWithMs);
                if (first.isValid()) oldestAge = std::max<qint64>(0, first.secsTo(QDateTime::currentDateTimeUtc()));
            }
        }
        if (oldest) sqlite3_finalize(oldest);
        out = QJsonObject{
            {QStringLiteral("sourceId"), sourceId},
            {QStringLiteral("lastSeenAt"), str(0)},
            {QStringLiteral("lastSequence"), sqlite3_column_type(stmt, 1) == SQLITE_NULL ? QJsonValue(QJsonValue::Null) : QJsonValue(sqlite3_column_int64(stmt, 1))},
            {QStringLiteral("sequenceGapCount"), static_cast<double>(sqlite3_column_int64(stmt, 2))},
            {QStringLiteral("acceptedMessages"), static_cast<double>(sqlite3_column_int64(stmt, 3))},
            {QStringLiteral("duplicateMessages"), static_cast<double>(sqlite3_column_int64(stmt, 4))},
            {QStringLiteral("rejectedMessages"), static_cast<double>(sqlite3_column_int64(stmt, 5))},
            {QStringLiteral("authFailures"), static_cast<double>(sqlite3_column_int64(stmt, 6))},
            {QStringLiteral("processingFailures"), static_cast<double>(sqlite3_column_int64(stmt, 7))},
            {QStringLiteral("averageIngressLatency"), sqlite3_column_double(stmt, 8)},
            {QStringLiteral("averageNormalizeLatency"), sqlite3_column_double(stmt, 9)},
            {QStringLiteral("oldestPendingMessageAge"), static_cast<double>(oldestAge)},
            {QStringLiteral("credentialStatus"), effectiveCredentialStatus(db, sourceId, str(11).toString())},
            {QStringLiteral("lastErrorCode"), str(12)},
            {QStringLiteral("updatedAt"), str(13)}
        };
    }
    sqlite3_finalize(stmt);
    return out;
}

inline QJsonObject sourceSummary(sqlite3* db, const QString& sourceId, ProjectError& e) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT s.id,s.source_type,s.source_type_version,s.site_id,s.area_id,s.display_name,s.enabled,"
            "s.metadata_json,s.created_at,s.updated_at,s.disabled_at,a.name,si.name "
            "FROM source s JOIN area a ON a.id=s.area_id JOIN site si ON si.id=s.site_id WHERE s.id=?",
            -1, &stmt, nullptr) != SQLITE_OK) {
        sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source query failed"));
        return {};
    }
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        sourceErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("source not found"));
        return {};
    }
    const auto str = [&](int col) -> QJsonValue {
        if (sqlite3_column_type(stmt, col) == SQLITE_NULL) return QJsonValue(QJsonValue::Null);
        return QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, col)));
    };
    QJsonObject out{
        {QStringLiteral("sourceId"), str(0)}, {QStringLiteral("sourceType"), str(1)},
        {QStringLiteral("sourceTypeVersion"), static_cast<int>(sqlite3_column_int(stmt, 2))},
        {QStringLiteral("siteId"), str(3)}, {QStringLiteral("areaId"), str(4)},
        {QStringLiteral("displayName"), str(5)}, {QStringLiteral("enabled"), sqlite3_column_int(stmt, 6) == 1},
        {QStringLiteral("metadata"), parseObjectColumn(text(stmt, 7))},
        {QStringLiteral("createdAt"), str(8)}, {QStringLiteral("updatedAt"), str(9)},
        {QStringLiteral("disabledAt"), str(10)}, {QStringLiteral("areaName"), str(11)},
        {QStringLiteral("siteName"), str(12)},
        {QStringLiteral("points"), pointsForSource(db, sourceId)},
        {QStringLiteral("health"), healthSummary(db, sourceId)}
    };
    const QJsonObject credential = latestCredentialSummary(db, sourceId);
    out.insert(QStringLiteral("credential"), credential.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(credential));
    sqlite3_finalize(stmt);
    return out;
}

inline bool areaBelongsToSite(sqlite3* db, const QString& areaId, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM area WHERE id=? AND site_id=? AND status='ACTIVE'", -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

inline bool siteExists(sqlite3* db, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM site WHERE id=? AND status='ACTIVE'", -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

inline QString randomSecret() {
    QByteArray bytes;
    if (!fgRandomBytes(bytes, 32)) return {};
    return QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

inline QJsonArray parseStringArray(const QJsonValue& value) {
    return value.toArray();
}

inline bool validCidrList(const QJsonValue& value, QJsonArray& out, QString& reason) {
    if (value.isUndefined() || value.isNull()) return true;
    if (!value.isArray()) {
        reason = QStringLiteral("allowedCidrs must be an array");
        return false;
    }
    for (const QJsonValue& item : value.toArray()) {
        if (!item.isString() || item.toString().size() > 128) {
            reason = QStringLiteral("allowedCidrs contains an invalid entry");
            return false;
        }
        const QString cidr = item.toString();
        const qsizetype slash = cidr.indexOf('/');
        if (slash <= 0 || slash == cidr.size() - 1) {
            reason = QStringLiteral("allowedCidrs entries must include a prefix length");
            return false;
        }
        const QHostAddress address(cidr.left(slash));
        bool ok = false;
        const int prefix = cidr.mid(slash + 1).toInt(&ok);
        const int maxPrefix = address.protocol() == QAbstractSocket::IPv4Protocol ? 32 : 128;
        if (address.isNull() || !ok || prefix < 0 || prefix > maxPrefix) {
            reason = QStringLiteral("allowedCidrs contains an invalid subnet");
            return false;
        }
        out.append(cidr);
    }
    return true;
}

inline bool validCredentialOptions(const QJsonObject& options, QString* expiresAt, QJsonArray* cidrs,
                            QString* mtlsFingerprint, ProjectError& e) {
    static const QSet<QString> allowed{
        QStringLiteral("expiresAt"), QStringLiteral("allowedCidrs"), QStringLiteral("mtlsFingerprint")
    };
    for (auto it = options.begin(); it != options.end(); ++it) {
        if (!allowed.contains(it.key())) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("credential contains an unsupported field"));
            return false;
        }
    }
    if (options.contains(QStringLiteral("expiresAt")) && !options.value(QStringLiteral("expiresAt")).isNull()) {
        if (!options.value(QStringLiteral("expiresAt")).isString()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("expiresAt must be a UTC timestamp"));
            return false;
        }
        const QDateTime parsed = QDateTime::fromString(options.value(QStringLiteral("expiresAt")).toString(), Qt::ISODateWithMs);
        if (!parsed.isValid()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("expiresAt must be a UTC timestamp"));
            return false;
        }
        if (parsed.toUTC() <= QDateTime::currentDateTimeUtc()) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("expiresAt must be in the future"));
            return false;
        }
        *expiresAt = parsed.toUTC().toString(Qt::ISODateWithMs);
    }
    if (options.contains(QStringLiteral("allowedCidrs"))) {
        QString reason;
        if (!validCidrList(options.value(QStringLiteral("allowedCidrs")), *cidrs, reason)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), reason);
            return false;
        }
    }
    if (options.contains(QStringLiteral("mtlsFingerprint")) && !options.value(QStringLiteral("mtlsFingerprint")).isNull()) {
        const QString fingerprint = options.value(QStringLiteral("mtlsFingerprint")).toString();
        if (!options.value(QStringLiteral("mtlsFingerprint")).isString() || fingerprint.isEmpty()
            || fingerprint.size() > 128 || !safeIdentifier(QString(fingerprint).replace(':', ""))) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("mtlsFingerprint is invalid"));
            return false;
        }
        *mtlsFingerprint = fingerprint;
    }
    return true;
}

inline bool insertCredential(sqlite3* db, const QString& sourceId, const QString& rotatedFrom,
                      const QString& expiresAt, const QJsonArray& cidrs,
                      const QString& mtlsFingerprint, QJsonObject& out, ProjectError& e) {
    const QString secret = randomSecret();
    if (secret.isEmpty()) {
        sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential secret generation failed"));
        return false;
    }
    QString cryptoError;
    QByteArray plain = secret.toUtf8();
    const QByteArray cipher = fgSecretProtect(plain, &cryptoError);
    plain.fill('\0');
    if (cipher.isEmpty()) {
        sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential encryption failed"));
        return false;
    }
    const QString credentialId = QStringLiteral("cred-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString ts = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db,
            "INSERT INTO source_credential(id,source_id,secret_cipher,secret_fingerprint,status,expires_at,allowed_cidrs_json,mtls_fingerprint,created_at,updated_at,rotated_from) "
            "VALUES(?,?,?,?, 'ACTIVE', ?, ?, ?, ?, ?, ?)", -1, &stmt, nullptr) != SQLITE_OK) {
        sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential insert failed"));
        return false;
    }
    sqlite3_bind_text(stmt, 1, credentialId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_blob(stmt, 3, cipher.constData(), cipher.size(), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, fgSha256Hex(cipher).toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (expiresAt.isEmpty()) sqlite3_bind_null(stmt, 5);
    else sqlite3_bind_text(stmt, 5, expiresAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const QByteArray cidrJson = QJsonDocument(cidrs).toJson(QJsonDocument::Compact);
    sqlite3_bind_text(stmt, 6, cidrJson.constData(), cidrJson.size(), SQLITE_TRANSIENT);
    if (mtlsFingerprint.isEmpty()) sqlite3_bind_null(stmt, 7);
    else sqlite3_bind_text(stmt, 7, mtlsFingerprint.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 8, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 9, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (rotatedFrom.isEmpty()) sqlite3_bind_null(stmt, 10);
    else sqlite3_bind_text(stmt, 10, rotatedFrom.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    if (!ok) {
        sourceErr(e, QStringLiteral("CONFLICT"), QStringLiteral("credential could not be created"));
        return false;
    }
    out = QJsonObject{{QStringLiteral("credentialId"), credentialId},
                      {QStringLiteral("sourceId"), sourceId},
                      {QStringLiteral("hasSecret"), true},
                      {QStringLiteral("status"), QStringLiteral("ACTIVE")},
                      {QStringLiteral("expiresAt"), expiresAt.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(expiresAt)},
                      {QStringLiteral("allowedCidrs"), cidrs},
                      {QStringLiteral("mtlsFingerprint"), mtlsFingerprint.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(mtlsFingerprint)},
                      {QStringLiteral("createdAt"), ts},
                      {QStringLiteral("updatedAt"), ts}};
    // The plaintext secret is returned only to the immediate caller and is never
    // persisted or written to audit, IPC errors or logs.
    out.insert(QStringLiteral("secret"), secret);
    return true;
}

inline bool sourceSupportsIngress(const QJsonArray& capabilities) {
    for (const QJsonValue& value : capabilities) {
        const QString capability = value.toString();
        if (capability == QStringLiteral("telemetry") || capability == QStringLiteral("event")
            || capability == QStringLiteral("heartbeat") || capability == QStringLiteral("status")) {
            return true;
        }
    }
    return false;
}

inline QJsonObject findSourceTypeManifest(sqlite3* db, const QString& sourceType, int version, ProjectError& e) {
    SourceTypeRow row;
    if (!loadSourceType(db, sourceType, version, row, e)) return {};
    return row.manifest;
}

} // namespace factoryguard::data_internal::sources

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

namespace {

bool prepare(sqlite3* db, const QString& sql, sqlite3_stmt** stmt, QString* error) {
    if (sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, stmt, nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(db));
        return false;
    }
    return true;
}

QString text(sqlite3_stmt* stmt, int col) {
    const auto* value = sqlite3_column_text(stmt, col);
    return value ? QString::fromUtf8(reinterpret_cast<const char*>(value)) : QString();
}

qint64 integer(sqlite3_stmt* stmt, int col) {
    return sqlite3_column_int64(stmt, col);
}

void sourceErr(ProjectError& e, const QString& code, const QString& message, bool retryable = false) {
    e.code = code;
    e.message = message;
    e.retryable = retryable;
}

bool safeIdentifier(const QString& value, int minLength = 1, int maxLength = 128) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._:-]{0,127}$"));
    return value.size() >= minLength && value.size() <= maxLength && pattern.match(value).hasMatch();
}

bool sourceTypeCode(const QString& value) {
    static const QRegularExpression pattern(QStringLiteral("^[a-z0-9](?:[a-z0-9_]{0,62}[a-z0-9])?$"));
    return value.size() >= 2 && value.size() <= 64 && pattern.match(value).hasMatch();
}

bool pointCode(const QString& value) {
    return sourceTypeCode(value);
}

bool extensionKey(const QString& value) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z][A-Za-z0-9_]{1,63}$"));
    return pattern.match(value).hasMatch();
}

bool hasControlCharacters(const QString& value) {
    return std::any_of(value.cbegin(), value.cend(), [](QChar character) {
        const ushort code = character.unicode();
        return code < 0x20 || code == 0x7f;
    });
}

bool safeUnit(const QString& value) {
    if (value.isEmpty() || value.size() > 32 || hasControlCharacters(value)
        || value.trimmed() != value || value.startsWith('/')) {
        return false;
    }
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9%µ°Ω][A-Za-z0-9%µ°Ω./^_-]{0,31}$"));
    return pattern.match(value).hasMatch();
}

bool safeManifestText(const QString& value, int maxLength) {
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

bool metadataKeySafe(const QString& key) {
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

bool validateMetadataValue(const QJsonValue& value, int depth, ProjectError& e) {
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

bool validateSourceMetadata(const QJsonObject& metadata, ProjectError& e) {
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

bool rejectUnknownSourceFields(const QJsonObject& object, const QSet<QString>& allowed,
                               ProjectError& e) {
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (!allowed.contains(it.key())) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("request contains an unsupported field"));
            return false;
        }
    }
    return true;
}

QString effectiveCredentialStatus(sqlite3* db, const QString& sourceId, const QString& storedStatus) {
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

bool finiteNumber(const QJsonValue& value, double& out) {
    if (!value.isDouble()) return false;
    out = value.toDouble();
    return std::isfinite(out);
}

bool integerNumber(const QJsonValue& value, qint64& out) {
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    if (!std::isfinite(number) || std::floor(number) != number
        || number < -9007199254740992.0 || number > 9007199254740992.0) {
        return false;
    }
    out = static_cast<qint64>(number);
    return true;
}

bool validateValueSchema(const QJsonObject& schema, const QString& label, ProjectError& e,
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

QJsonObject capabilityArrayToObject(const QJsonObject& manifest) {
    QJsonObject out = manifest;
    return out;
}

bool validateManifest(const QJsonObject& manifest, ProjectError& e) {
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

bool loadSourceType(sqlite3* db, const QString& sourceType, int version, SourceTypeRow& row, ProjectError& e) {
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

QJsonObject parseObjectColumn(const QString& value) {
    return QJsonDocument::fromJson(value.toUtf8()).object();
}

QJsonObject credentialSummary(const QJsonObject& row, bool includeSource = false) {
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

QJsonObject latestCredentialSummary(sqlite3* db, const QString& sourceId) {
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

QJsonArray pointsForSource(sqlite3* db, const QString& sourceId) {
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

QJsonObject healthSummary(sqlite3* db, const QString& sourceId) {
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

QJsonObject sourceSummary(sqlite3* db, const QString& sourceId, ProjectError& e) {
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

bool areaBelongsToSite(sqlite3* db, const QString& areaId, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM area WHERE id=? AND site_id=? AND status='ACTIVE'", -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

bool siteExists(sqlite3* db, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM site WHERE id=? AND status='ACTIVE'", -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

QString randomSecret() {
    QByteArray bytes;
    if (!fgRandomBytes(bytes, 32)) return {};
    return QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

QJsonArray parseStringArray(const QJsonValue& value) {
    return value.toArray();
}

bool validCidrList(const QJsonValue& value, QJsonArray& out, QString& reason) {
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

bool validCredentialOptions(const QJsonObject& options, QString* expiresAt, QJsonArray* cidrs,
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

bool insertCredential(sqlite3* db, const QString& sourceId, const QString& rotatedFrom,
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

bool sourceSupportsIngress(const QJsonArray& capabilities) {
    for (const QJsonValue& value : capabilities) {
        const QString capability = value.toString();
        if (capability == QStringLiteral("telemetry") || capability == QStringLiteral("event")
            || capability == QStringLiteral("heartbeat") || capability == QStringLiteral("status")) {
            return true;
        }
    }
    return false;
}

QJsonObject findSourceTypeManifest(sqlite3* db, const QString& sourceType, int version, ProjectError& e) {
    SourceTypeRow row;
    if (!loadSourceType(db, sourceType, version, row, e)) return {};
    return row.manifest;
}

} // namespace

QJsonObject DataStore::methodSources(const QString& method, const QJsonObject& p, ProjectError& e) {
    const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
    if (method == QStringLiteral("source_type.list") || method == QStringLiteral("source_type.get")) {
        if (requester.isEmpty()) {
            sourceErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("requester is required"));
            return {};
        }
        ProjectError contextError;
        const QJsonObject context = userContext(requester, contextError);
        if (contextError.isError()) {
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        QString sql = QStringLiteral(
            "SELECT source_type,version,display_name,capabilities_json,manifest_json,checksum "
            "FROM source_type_version");
        if (method == QStringLiteral("source_type.get")) {
            const QString sourceType = p.value(QStringLiteral("sourceType")).toString();
            const int version = p.value(QStringLiteral("version")).toInt(0);
            if (sourceType.isEmpty()) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sourceType is required"));
                return {};
            }
            sql += QStringLiteral(" WHERE source_type=?");
            if (version > 0) sql += QStringLiteral(" AND version=?");
        }
        sql += QStringLiteral(" ORDER BY source_type,version");
        if (!prepare(db_, sql, &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source type list failed"));
            return {};
        }
        int bindIndex = 1;
        if (method == QStringLiteral("source_type.get")) {
            sqlite3_bind_text(stmt, bindIndex++, p.value(QStringLiteral("sourceType")).toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (p.value(QStringLiteral("version")).toInt(0) > 0) sqlite3_bind_int(stmt, bindIndex, p.value(QStringLiteral("version")).toInt());
        }
        QJsonArray list;
        QJsonObject single;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QJsonObject manifest = QJsonDocument::fromJson(text(stmt, 4).toUtf8()).object();
            QJsonObject out = manifest;
            out.insert(QStringLiteral("checksum"), text(stmt, 5));
            list.append(out);
            single = out;
        }
        sqlite3_finalize(stmt);
        if (method == QStringLiteral("source_type.get")) {
            if (single.isEmpty()) {
                sourceErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("source type version not found"));
                return {};
            }
            return QJsonObject{{QStringLiteral("sourceType"), single}};
        }
        return QJsonObject{{QStringLiteral("sourceTypes"), list}};
    }

    if (method == QStringLiteral("source_type.create")) {
        if (!isRoot(requester)) {
            sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can create source types"));
            return {};
        }
        QJsonObject manifest = p;
        manifest.remove(QStringLiteral("requesterUserId"));
        if (!validateManifest(manifest, e)) return {};
        const QString sourceType = manifest.value(QStringLiteral("sourceType")).toString();
        const int version = manifest.value(QStringLiteral("version")).toInt();
        sqlite3_stmt* existing = nullptr;
        if (!prepare(db_, "SELECT v.checksum,st.is_builtin FROM source_type_version v JOIN source_type st ON st.source_type=v.source_type WHERE v.source_type=? AND v.version=?", &existing, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source type lookup failed"));
            return {};
        }
        sqlite3_bind_text(existing, 1, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(existing, 2, version);
        if (sqlite3_step(existing) == SQLITE_ROW) {
            const bool builtin = sqlite3_column_int(existing, 1) == 1;
            sqlite3_finalize(existing);
            sourceErr(e, QStringLiteral("CONFLICT"),
                      builtin ? QStringLiteral("built-in source type version already exists")
                              : QStringLiteral("source type version already exists"));
            return {};
        }
        sqlite3_finalize(existing);
        // A type name owned by a built-in cannot be extended by a custom manifest.
        existing = nullptr;
        if (prepare(db_, "SELECT is_builtin FROM source_type WHERE source_type=?", &existing, nullptr)) {
            sqlite3_bind_text(existing, 1, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(existing) == SQLITE_ROW && sqlite3_column_int(existing, 0) == 1) {
                sqlite3_finalize(existing);
                sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("built-in source types are managed by migrations"));
                return {};
            }
        }
        if (existing) sqlite3_finalize(existing);
        const QByteArray bytes = QJsonDocument(manifest).toJson(QJsonDocument::Compact);
        const QString checksum = fgSha256Hex(bytes);
        const QByteArray capabilities = QJsonDocument(manifest.value(QStringLiteral("capabilities")).toArray()).toJson(QJsonDocument::Compact);
        const QString ts = now();
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source type transaction failed"));
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        bool ok = prepare(db_, "INSERT OR IGNORE INTO source_type(source_type,is_builtin,created_at) VALUES(?,0,?)", &stmt, nullptr);
        if (ok) {
            sqlite3_bind_text(stmt, 1, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok) ok = prepare(db_, "INSERT INTO source_type_version(source_type,version,display_name,capabilities_json,manifest_json,checksum,created_at) VALUES(?,?,?,?,?,?,?)", &stmt, nullptr);
        if (ok) {
            sqlite3_bind_text(stmt, 1, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 2, version);
            sqlite3_bind_text(stmt, 3, manifest.value(QStringLiteral("displayName")).toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 4, capabilities.constData(), capabilities.size(), SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 5, bytes.constData(), bytes.size(), SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 6, checksum.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 7, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (!ok) {
            exec(db_, "ROLLBACK;", nullptr);
            sourceErr(e, QStringLiteral("CONFLICT"), QStringLiteral("source type version could not be created"));
            return {};
        }
        if (!exec(db_, "COMMIT;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source type commit failed"));
            return {};
        }
        audit(requester, QStringLiteral("SOURCE_TYPE_CREATE"), QStringLiteral("SOURCE_TYPE"),
              sourceType + QStringLiteral("@") + QString::number(version), QStringLiteral("SUCCESS"));
        return QJsonObject{{QStringLiteral("created"), true},
                           {QStringLiteral("sourceType"), sourceType},
                           {QStringLiteral("version"), version},
                           {QStringLiteral("checksum"), checksum},
                           {QStringLiteral("manifest"), manifest}};
    }

    if (method == QStringLiteral("source.list")) {
        if (requester.isEmpty()) {
            sourceErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("requester is required"));
            return {};
        }
        if (!authorize(requester, QStringLiteral("source.view"), {}, e)) return {};
        const QString siteFilter = p.value(QStringLiteral("siteId")).toString();
        if (!siteFilter.isEmpty() && !isRoot(requester) && !userInSite(requester, siteFilter)) {
            sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("permission denied"));
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        QString sql = QStringLiteral("SELECT id,site_id FROM source");
        if (!siteFilter.isEmpty()) sql += QStringLiteral(" WHERE site_id=?");
        sql += QStringLiteral(" ORDER BY created_at,id");
        if (!prepare(db_, sql, &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source list failed"));
            return {};
        }
        if (!siteFilter.isEmpty()) sqlite3_bind_text(stmt, 1, siteFilter.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        QJsonArray sources;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QString sourceId = text(stmt, 0);
            const QString siteId = text(stmt, 1);
            if (!isRoot(requester) && !userInSite(requester, siteId)) continue;
            ProjectError rowError;
            const QJsonObject summary = sourceSummary(db_, sourceId, rowError);
            if (!rowError.isError()) sources.append(summary);
        }
        sqlite3_finalize(stmt);
        return QJsonObject{{QStringLiteral("sources"), sources}};
    }

    if (method == QStringLiteral("source.get") || method == QStringLiteral("source.point.list")
        || method == QStringLiteral("source.health.get") || method == QStringLiteral("source.credential.list")) {
        const QString sourceId = p.value(QStringLiteral("sourceId")).toString();
        if (requester.isEmpty() || sourceId.isEmpty()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId and sourceId are required"));
            return {};
        }
        if (!isRoot(requester) && !authorize(requester, QStringLiteral("source.view"), {}, e)) return {};
        ProjectError lookupError;
        const QJsonObject source = sourceSummary(db_, sourceId, lookupError);
        if (lookupError.isError()) {
            sourceErr(e, lookupError.code, lookupError.message);
            return {};
        }
        const QString siteId = source.value(QStringLiteral("siteId")).toString();
        if (!isRoot(requester) && !userInSite(requester, siteId)) {
            sourceErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("source not found"));
            return {};
        }
        if (method == QStringLiteral("source.get")) return QJsonObject{{QStringLiteral("source"), source}};
        if (method == QStringLiteral("source.point.list")) return QJsonObject{{QStringLiteral("points"), source.value(QStringLiteral("points"))}};
        if (method == QStringLiteral("source.health.get")) return QJsonObject{{QStringLiteral("health"), source.value(QStringLiteral("health"))}};
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_,
                "SELECT id,source_id,status,expires_at,allowed_cidrs_json,mtls_fingerprint,created_at,updated_at,disabled_at "
                "FROM source_credential WHERE source_id=? ORDER BY created_at DESC", &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential list failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        QJsonArray credentials;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            QJsonObject row{{QStringLiteral("id"), text(stmt, 0)},
                            {QStringLiteral("sourceId"), text(stmt, 1)},
                            {QStringLiteral("status"), text(stmt, 2)},
                            {QStringLiteral("expiresAt"), sqlite3_column_type(stmt, 3) == SQLITE_NULL ? QJsonValue(QJsonValue::Null) : QJsonValue(text(stmt, 3))},
                            {QStringLiteral("allowedCidrs"), QJsonDocument::fromJson(text(stmt, 4).toUtf8()).array()},
                            {QStringLiteral("mtlsFingerprint"), sqlite3_column_type(stmt, 5) == SQLITE_NULL ? QJsonValue(QJsonValue::Null) : QJsonValue(text(stmt, 5))},
                            {QStringLiteral("createdAt"), text(stmt, 6)},
                            {QStringLiteral("updatedAt"), text(stmt, 7)},
                            {QStringLiteral("disabledAt"), sqlite3_column_type(stmt, 8) == SQLITE_NULL ? QJsonValue(QJsonValue::Null) : QJsonValue(text(stmt, 8))}};
            credentials.append(credentialSummary(row));
        }
        sqlite3_finalize(stmt);
        return QJsonObject{{QStringLiteral("credentials"), credentials}};
    }

    if (method == QStringLiteral("source.create")) {
        if (requester.isEmpty()) {
            sourceErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("requester is required"));
            return {};
        }
        if (!rejectUnknownSourceFields(p, {
                QStringLiteral("requesterUserId"), QStringLiteral("sourceId"), QStringLiteral("sourceType"),
                QStringLiteral("sourceTypeVersion"), QStringLiteral("siteId"), QStringLiteral("areaId"),
                QStringLiteral("displayName"), QStringLiteral("metadata"), QStringLiteral("credential")}, e)) {
            return {};
        }
        const QString sourceType = p.value(QStringLiteral("sourceType")).toString();
        const int version = p.value(QStringLiteral("sourceTypeVersion")).toInt(0);
        const QString siteId = p.value(QStringLiteral("siteId")).toString();
        const QString areaId = p.value(QStringLiteral("areaId")).toString();
        const QString displayName = p.value(QStringLiteral("displayName")).toString().trimmed();
        QString sourceId = p.value(QStringLiteral("sourceId")).toString();
        if (sourceType.isEmpty() || version <= 0 || siteId.isEmpty() || areaId.isEmpty()
            || displayName.isEmpty() || displayName.size() > 64 || !safeManifestText(displayName, 64)) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid source binding"));
            return {};
        }
        if (!sourceId.isEmpty() && !safeIdentifier(sourceId, 2, 64)) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sourceId is invalid"));
            return {};
        }
        if (sourceId.isEmpty()) sourceId = QStringLiteral("src-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (!isRoot(requester) && !authorize(requester, QStringLiteral("source.manage"), siteId, e)) return {};
        if (!siteExists(db_, siteId) || !areaBelongsToSite(db_, areaId, siteId)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("site or area binding is invalid"));
            return {};
        }
        ProjectError typeError;
        SourceTypeRow typeRow;
        if (!loadSourceType(db_, sourceType, version, typeRow, typeError)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("unknown source type or version"));
            return {};
        }
        const bool hasMachineCapability = sourceSupportsIngress(typeRow.capabilities);
        QJsonObject credentialOptions;
        if (p.contains(QStringLiteral("credential"))) {
            if (!hasMachineCapability) {
                sourceErr(e, QStringLiteral("VALIDATION_FAILED"),
                          QStringLiteral("this source type cannot use machine ingress credentials"));
                return {};
            }
            if (!isRoot(requester)) {
                sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can configure source credentials"));
                return {};
            }
            if (!p.value(QStringLiteral("credential")).isObject()) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("credential must be an object"));
                return {};
            }
            credentialOptions = p.value(QStringLiteral("credential")).toObject();
        }
        QString expiresAt;
        QJsonArray cidrs;
        QString mtls;
        if (!validCredentialOptions(credentialOptions, &expiresAt, &cidrs, &mtls, e)) return {};
        QJsonObject metadata;
        if (p.contains(QStringLiteral("metadata"))) {
            if (!p.value(QStringLiteral("metadata")).isObject()) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("metadata must be an object"));
                return {};
            }
            metadata = p.value(QStringLiteral("metadata")).toObject();
            if (!validateSourceMetadata(metadata, e)) return {};
        }
        sqlite3_stmt* exists = nullptr;
        if (!prepare(db_, "SELECT 1 FROM source WHERE id=?", &exists, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source lookup failed"));
            return {};
        }
        sqlite3_bind_text(exists, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool duplicate = sqlite3_step(exists) == SQLITE_ROW;
        sqlite3_finalize(exists);
        if (duplicate) {
            sourceErr(e, QStringLiteral("CONFLICT"), QStringLiteral("source already exists"));
            return {};
        }
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source transaction failed"));
            return {};
        }
        const QString ts = now();
        sqlite3_stmt* stmt = nullptr;
        bool ok = prepare(db_,
            "INSERT INTO source(id,source_type,source_type_version,site_id,area_id,display_name,enabled,metadata_json,created_at,updated_at) VALUES(?,?,?,?,?,?,1,?,?,?)",
            &stmt, nullptr);
        if (ok) {
            const QByteArray meta = QJsonDocument(metadata).toJson(QJsonDocument::Compact);
            sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 3, version);
            sqlite3_bind_text(stmt, 4, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 5, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 6, displayName.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 7, meta.constData(), meta.size(), SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 8, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 9, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok) {
            const QJsonArray points = typeRow.manifest.value(QStringLiteral("points")).toArray();
            for (const QJsonValue& pointValue : points) {
                if (!ok) break;
                const QJsonObject point = pointValue.toObject();
                const QString pointId = QStringLiteral("sp-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
                if (!prepare(db_,
                        "INSERT INTO source_point(id,source_id,code,display_name,data_type,unit,minimum,maximum,max_length,enum_values_json,created_at) VALUES(?,?,?,?,?,?,?,?,?,?,?)",
                        &stmt, nullptr)) {
                    ok = false;
                    break;
                }
                sqlite3_bind_text(stmt, 1, pointId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 3, point.value(QStringLiteral("code")).toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 4, point.value(QStringLiteral("displayName")).toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 5, point.value(QStringLiteral("dataType")).toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                if (point.value(QStringLiteral("unit")).isString() && !point.value(QStringLiteral("unit")).toString().isEmpty()) {
                    sqlite3_bind_text(stmt, 6, point.value(QStringLiteral("unit")).toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                } else sqlite3_bind_null(stmt, 6);
                if (point.value(QStringLiteral("minimum")).isDouble()) sqlite3_bind_double(stmt, 7, point.value(QStringLiteral("minimum")).toDouble());
                else sqlite3_bind_null(stmt, 7);
                if (point.value(QStringLiteral("maximum")).isDouble()) sqlite3_bind_double(stmt, 8, point.value(QStringLiteral("maximum")).toDouble());
                else sqlite3_bind_null(stmt, 8);
                if (point.value(QStringLiteral("maxLength")).isDouble()) sqlite3_bind_int64(stmt, 9, point.value(QStringLiteral("maxLength")).toInteger());
                else sqlite3_bind_null(stmt, 9);
                const QByteArray enums = QJsonDocument(point.value(QStringLiteral("enumValues")).toArray()).toJson(QJsonDocument::Compact);
                sqlite3_bind_text(stmt, 10, enums.constData(), enums.size(), SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 11, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                ok = sqlite3_step(stmt) == SQLITE_DONE;
                sqlite3_finalize(stmt);
            }
        }
        if (ok) {
            ok = prepare(db_,
                "INSERT INTO source_health(source_id,credential_status,updated_at) VALUES(?,?,?)",
                &stmt, nullptr);
            if (ok) {
                sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, hasMachineCapability && isRoot(requester) ? "ACTIVE" : "NONE", -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 3, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                ok = sqlite3_step(stmt) == SQLITE_DONE;
                sqlite3_finalize(stmt);
            }
        }
        QJsonObject credential;
        if (ok && isRoot(requester) && hasMachineCapability) {
            if (!insertCredential(db_, sourceId, {}, expiresAt, cidrs, mtls, credential, e)) ok = false;
        }
        if (!ok) {
            exec(db_, "ROLLBACK;", nullptr);
            if (!e.isError()) sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source create failed"));
            return {};
        }
        if (!exec(db_, "COMMIT;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source commit failed"));
            return {};
        }
        audit(requester, QStringLiteral("SOURCE_CREATE"), QStringLiteral("SOURCE"), sourceId,
              QStringLiteral("SUCCESS"), sourceType + QStringLiteral("@") + QString::number(version));
        {
            sqlite3_stmt* node = nullptr;
            if (prepare(db_, "INSERT OR IGNORE INTO topology_node(id,site_id,area_id,node_kind,ref_type,ref_id,display_name,protocol,preview_mode,status,remark,metadata_json,created_at,updated_at) VALUES(?,?,?,'SENSOR','SOURCE',?,?,?,'TELEMETRY','ONLINE','','{}',?,?)", &node, nullptr)) {
                const QString nodeId = QStringLiteral("node-source-") + sourceId;
                sqlite3_bind_text(node, 1, nodeId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 3, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 4, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 5, displayName.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 6, sourceType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 7, now().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 8, now().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_step(node);
                sqlite3_finalize(node);
            }
        }
        emitSituationEvent(siteId, QStringLiteral("SOURCE_CREATED"), sourceId, QStringLiteral("low"),
                           QStringLiteral("source-created"),
                           QJsonObject{{QStringLiteral("sourceType"), sourceType},
                                       {QStringLiteral("displayName"), displayName}});
        ProjectError summaryError;
        const QJsonObject summary = sourceSummary(db_, sourceId, summaryError);
        QJsonObject out{{QStringLiteral("created"), true},
                        {QStringLiteral("source"), summary},
                        {QStringLiteral("credential"), credential.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(credential)},
                        {QStringLiteral("sourceId"), sourceId}};
        const QString secret = credential.value(QStringLiteral("secret")).toString();
        if (!secret.isEmpty()) {
            QJsonObject publicCredential = credential;
            publicCredential.remove(QStringLiteral("secret"));
            out.insert(QStringLiteral("credential"), publicCredential);
            out.insert(QStringLiteral("secret"), secret);
        }
        return out;
    }

    if (method == QStringLiteral("source.update")) {
        const QString sourceId = p.value(QStringLiteral("sourceId")).toString();
        if (requester.isEmpty() || sourceId.isEmpty()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId and sourceId are required"));
            return {};
        }
        if (!rejectUnknownSourceFields(p, {
                QStringLiteral("requesterUserId"), QStringLiteral("sourceId"), QStringLiteral("displayName"),
                QStringLiteral("metadata"), QStringLiteral("siteId"), QStringLiteral("areaId"),
                QStringLiteral("sourceType"), QStringLiteral("sourceTypeVersion"), QStringLiteral("enabled")}, e)) {
            return {};
        }
        ProjectError lookupError;
        const QJsonObject current = sourceSummary(db_, sourceId, lookupError);
        if (lookupError.isError()) {
            sourceErr(e, lookupError.code, lookupError.message);
            return {};
        }
        const QString currentSite = current.value(QStringLiteral("siteId")).toString();
        if (!isRoot(requester) && !authorize(requester, QStringLiteral("source.manage"), currentSite, e)) return {};
        if (p.contains(QStringLiteral("sourceType")) || p.contains(QStringLiteral("sourceTypeVersion"))) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("sourceType cannot be changed in place"));
            return {};
        }
        if (p.contains(QStringLiteral("enabled"))) {
            sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("use source.disable to disable a source"));
            return {};
        }
        QString displayName = current.value(QStringLiteral("displayName")).toString();
        QJsonObject metadata = current.value(QStringLiteral("metadata")).toObject();
        QString siteId = currentSite;
        QString areaId = current.value(QStringLiteral("areaId")).toString();
        bool changed = false;
        if (p.contains(QStringLiteral("displayName"))) {
            displayName = p.value(QStringLiteral("displayName")).toString().trimmed();
            if (displayName.isEmpty() || displayName.size() > 64 || !safeManifestText(displayName, 64)) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("displayName is invalid"));
                return {};
            }
            changed = true;
        }
        if (p.contains(QStringLiteral("metadata"))) {
            if (!p.value(QStringLiteral("metadata")).isObject()) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("metadata must be an object"));
                return {};
            }
            metadata = p.value(QStringLiteral("metadata")).toObject();
            if (!validateSourceMetadata(metadata, e)) return {};
            changed = true;
        }
        if (p.contains(QStringLiteral("siteId"))) {
            siteId = p.value(QStringLiteral("siteId")).toString();
            changed = true;
        }
        if (p.contains(QStringLiteral("areaId"))) {
            areaId = p.value(QStringLiteral("areaId")).toString();
            changed = true;
        }
        if (!changed) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("no updatable fields were provided"));
            return {};
        }
        if (!siteExists(db_, siteId) || !areaBelongsToSite(db_, areaId, siteId)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("site or area binding is invalid"));
            return {};
        }
        if (siteId != currentSite && !isRoot(requester) && !authorize(requester, QStringLiteral("source.manage"), siteId, e)) return {};
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "UPDATE source SET site_id=?,area_id=?,display_name=?,metadata_json=?,updated_at=? WHERE id=?", &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source update failed"));
            return {};
        }
        const QByteArray meta = QJsonDocument(metadata).toJson(QJsonDocument::Compact);
        sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, displayName.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, meta.constData(), meta.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, now().toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 6, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source update failed"));
            return {};
        }
        audit(requester, QStringLiteral("SOURCE_UPDATE"), QStringLiteral("SOURCE"), sourceId, QStringLiteral("SUCCESS"));
        {
            sqlite3_stmt* node = nullptr;
            if (prepare(db_, "UPDATE topology_node SET site_id=?,area_id=?,display_name=?,updated_at=? WHERE ref_type='SOURCE' AND ref_id=?", &node, nullptr)) {
                sqlite3_bind_text(node, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 2, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 3, displayName.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 4, now().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 5, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_step(node);
                sqlite3_finalize(node);
            }
        }
        emitSituationEvent(siteId, QStringLiteral("SOURCE_UPDATED"), sourceId, QStringLiteral("low"),
                           QStringLiteral("source-updated"),
                           QJsonObject{{QStringLiteral("displayName"), displayName}});
        ProjectError summaryError;
        return QJsonObject{{QStringLiteral("updated"), true},
                           {QStringLiteral("source"), sourceSummary(db_, sourceId, summaryError)}};
    }

    if (method == QStringLiteral("source.disable")) {
        const QString sourceId = p.value(QStringLiteral("sourceId")).toString();
        if (!isRoot(requester)) {
            sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can disable a source"));
            return {};
        }
        if (sourceId.isEmpty()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sourceId is required"));
            return {};
        }
        ProjectError lookupError;
        const QJsonObject source = sourceSummary(db_, sourceId, lookupError);
        if (lookupError.isError()) {
            sourceErr(e, lookupError.code, lookupError.message);
            return {};
        }
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source disable transaction failed"));
            return {};
        }
        const QString ts = now();
        sqlite3_stmt* stmt = nullptr;
        bool ok = prepare(db_, "UPDATE source SET enabled=0,disabled_at=?,updated_at=? WHERE id=?", &stmt, nullptr);
        if (ok) {
            sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok) ok = prepare(db_, "UPDATE source_credential SET status='DISABLED',disabled_at=?,updated_at=? WHERE source_id=? AND status='ACTIVE'", &stmt, nullptr);
        if (ok) {
            sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok) ok = prepare(db_, "UPDATE source_health SET credential_status='DISABLED',updated_at=? WHERE source_id=?", &stmt, nullptr);
        if (ok) {
            sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (!ok || !exec(db_, "COMMIT;", nullptr)) {
            exec(db_, "ROLLBACK;", nullptr);
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source disable failed"));
            return {};
        }
        audit(requester, QStringLiteral("SOURCE_DISABLE"), QStringLiteral("SOURCE"), sourceId, QStringLiteral("SUCCESS"));
        {
            sqlite3_stmt* node = nullptr;
            if (prepare(db_, "UPDATE topology_node SET status='DISABLED',updated_at=? WHERE ref_type='SOURCE' AND ref_id=?", &node, nullptr)) {
                sqlite3_bind_text(node, 1, now().toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(node, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_step(node);
                sqlite3_finalize(node);
            }
        }
        emitSituationEvent(source.value(QStringLiteral("siteId")).toString(), QStringLiteral("SOURCE_DISABLED"), sourceId,
                           QStringLiteral("medium"), QStringLiteral("source-disabled"));
        ProjectError summaryError;
        return QJsonObject{{QStringLiteral("disabled"), true},
                           {QStringLiteral("source"), sourceSummary(db_, sourceId, summaryError)}};
    }

    if (method == QStringLiteral("source.credential.create") || method == QStringLiteral("source.credential.rotate")) {
        const QString sourceId = p.value(QStringLiteral("sourceId")).toString();
        if (!isRoot(requester)) {
            sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can manage source credentials"));
            return {};
        }
        if (sourceId.isEmpty()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sourceId is required"));
            return {};
        }
        ProjectError lookupError;
        const QJsonObject source = sourceSummary(db_, sourceId, lookupError);
        if (lookupError.isError()) {
            sourceErr(e, lookupError.code, lookupError.message);
            return {};
        }
        if (!source.value(QStringLiteral("enabled")).toBool()) {
            sourceErr(e, QStringLiteral("CONFLICT"), QStringLiteral("source is disabled"));
            return {};
        }
        SourceTypeRow typeRow;
        const SourceTypeRow* typePtr = &typeRow;
        if (!loadSourceType(db_, source.value(QStringLiteral("sourceType")).toString(),
                            source.value(QStringLiteral("sourceTypeVersion")).toInt(), typeRow, lookupError)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("source type is unavailable"));
            return {};
        }
        Q_UNUSED(typePtr);
        if (!sourceSupportsIngress(typeRow.capabilities)) {
            sourceErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("this source type cannot use machine ingress credentials"));
            return {};
        }
        int existingActive = 0;
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "SELECT COUNT(*),MAX(id) FROM source_credential WHERE source_id=? AND status='ACTIVE'", &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential lookup failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        bool hadActive = false;
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            existingActive = sqlite3_column_int(stmt, 0);
            hadActive = existingActive > 0;
        }
        sqlite3_finalize(stmt);
        if (method == QStringLiteral("source.credential.create") && hadActive) {
            sourceErr(e, QStringLiteral("CONFLICT"), QStringLiteral("an active credential already exists"));
            return {};
        }
        int graceSeconds = 0;
        if (method == QStringLiteral("source.credential.rotate") && p.contains(QStringLiteral("gracePeriodSeconds"))) {
            const QJsonValue graceValue = p.value(QStringLiteral("gracePeriodSeconds"));
            qint64 parsedGrace = 0;
            if (!integerNumber(graceValue, parsedGrace) || parsedGrace < 0 || parsedGrace > 86400) {
                sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("gracePeriodSeconds is invalid"));
                return {};
            }
            graceSeconds = static_cast<int>(parsedGrace);
        }
        if (p.contains(QStringLiteral("credential")) && !p.value(QStringLiteral("credential")).isObject()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("credential must be an object"));
            return {};
        }
        QJsonObject options = p.value(QStringLiteral("credential")).isObject()
            ? p.value(QStringLiteral("credential")).toObject() : p;
        if (method == QStringLiteral("source.credential.rotate")) {
            for (const QString& key : {QStringLiteral("sourceId"), QStringLiteral("requesterUserId"),
                                        QStringLiteral("gracePeriodSeconds"), QStringLiteral("credential")}) {
                options.remove(key);
            }
        } else {
            for (const QString& key : {QStringLiteral("sourceId"), QStringLiteral("requesterUserId")}) options.remove(key);
        }
        QString expiresAt;
        QJsonArray cidrs;
        QString mtls;
        if (!validCredentialOptions(options, &expiresAt, &cidrs, &mtls, e)) return {};
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential transaction failed"));
            return {};
        }
        const QString ts = now();
        QString rotatedFrom;
        if (method == QStringLiteral("source.credential.rotate") && hadActive) {
            if (!prepare(db_, "SELECT id FROM source_credential WHERE source_id=? AND status='ACTIVE' ORDER BY created_at DESC LIMIT 1", &stmt, nullptr)) {
                exec(db_, "ROLLBACK;", nullptr);
                sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential lookup failed"));
                return {};
            }
            sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) rotatedFrom = text(stmt, 0);
            sqlite3_finalize(stmt);
            if (graceSeconds > 0) {
                const QString graceUntil = QDateTime::currentDateTimeUtc().addSecs(graceSeconds).toString(Qt::ISODateWithMs);
                if (!prepare(db_, "UPDATE source_credential SET expires_at=?,updated_at=? WHERE source_id=? AND status='ACTIVE'", &stmt, nullptr)) {
                    exec(db_, "ROLLBACK;", nullptr);
                    sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential rotation failed"));
                    return {};
                }
                sqlite3_bind_text(stmt, 1, graceUntil.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_step(stmt);
                sqlite3_finalize(stmt);
            } else {
                if (!prepare(db_, "UPDATE source_credential SET status='DISABLED',disabled_at=?,updated_at=? WHERE source_id=? AND status='ACTIVE'", &stmt, nullptr)) {
                    exec(db_, "ROLLBACK;", nullptr);
                    sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential rotation failed"));
                    return {};
                }
                sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_step(stmt);
                sqlite3_finalize(stmt);
            }
        }
        QJsonObject credential;
        if (!insertCredential(db_, sourceId, rotatedFrom, expiresAt, cidrs, mtls, credential, e)) {
            exec(db_, "ROLLBACK;", nullptr);
            return {};
        }
        if (!prepare(db_, "UPDATE source_health SET credential_status='ACTIVE',updated_at=? WHERE source_id=?", &stmt, nullptr)) {
            exec(db_, "ROLLBACK;", nullptr);
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("health update failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool healthOk = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!healthOk) {
            exec(db_, "ROLLBACK;", nullptr);
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("health update failed"));
            return {};
        }
        if (!exec(db_, "COMMIT;", nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential commit failed"));
            return {};
        }
        audit(requester, method == QStringLiteral("source.credential.rotate")
                        ? QStringLiteral("SOURCE_CREDENTIAL_ROTATE") : QStringLiteral("SOURCE_CREDENTIAL_CREATE"),
              QStringLiteral("SOURCE_CREDENTIAL"), credential.value(QStringLiteral("credentialId")).toString(),
              QStringLiteral("SUCCESS"), sourceId);
        emitSituationEvent(source.value(QStringLiteral("siteId")).toString(),
                           QStringLiteral("SOURCE_CREDENTIAL_CHANGED"),
                           credential.value(QStringLiteral("credentialId")).toString(),
                           QStringLiteral("low"),
                           method == QStringLiteral("source.credential.rotate")
                               ? QStringLiteral("credential-rotated") : QStringLiteral("credential-created"));
        const QString secret = credential.value(QStringLiteral("secret")).toString();
        credential.remove(QStringLiteral("secret"));
        QJsonObject out{{QStringLiteral("sourceId"), sourceId},
                        {QStringLiteral("credential"), credential},
                        {QStringLiteral("secret"), secret}};
        if (method == QStringLiteral("source.credential.rotate")) out.insert(QStringLiteral("rotatedFrom"), rotatedFrom);
        return out;
    }

    if (method == QStringLiteral("source.credential.disable")) {
        const QString sourceId = p.value(QStringLiteral("sourceId")).toString();
        const QString credentialId = p.value(QStringLiteral("credentialId")).toString();
        if (!isRoot(requester)) {
            sourceErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can disable source credentials"));
            return {};
        }
        if (sourceId.isEmpty() || credentialId.isEmpty()) {
            sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sourceId and credentialId are required"));
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "SELECT id,status FROM source_credential WHERE id=? AND source_id=?", &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential lookup failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, credentialId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_ROW) {
            sqlite3_finalize(stmt);
            sourceErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("credential not found"));
            return {};
        }
        sqlite3_finalize(stmt);
        const QString ts = now();
        if (!prepare(db_, "UPDATE source_credential SET status='DISABLED',disabled_at=?,updated_at=? WHERE id=? AND source_id=?", &stmt, nullptr)) {
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential disable failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, credentialId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            sqlite3_finalize(stmt);
            sourceErr(e, QStringLiteral("INTERNAL"), QStringLiteral("credential disable failed"));
            return {};
        }
        sqlite3_finalize(stmt);
        int active = 0;
        if (prepare(db_, "SELECT COUNT(*) FROM source_credential WHERE source_id=? AND status='ACTIVE'", &stmt, nullptr)) {
            sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) active = sqlite3_column_int(stmt, 0);
            sqlite3_finalize(stmt);
        }
        const QString healthStatus = effectiveCredentialStatus(db_, sourceId, active > 0 ? "ACTIVE" : "DISABLED");
        if (prepare(db_, "UPDATE source_health SET credential_status=?,updated_at=? WHERE source_id=?", &stmt, nullptr)) {
            sqlite3_bind_text(stmt, 1, healthStatus.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_step(stmt);
            sqlite3_finalize(stmt);
        }
        audit(requester, QStringLiteral("SOURCE_CREDENTIAL_DISABLE"), QStringLiteral("SOURCE_CREDENTIAL"),
              credentialId, QStringLiteral("SUCCESS"), sourceId);
        emitSituationEvent({}, QStringLiteral("SOURCE_CREDENTIAL_CHANGED"), credentialId,
                           QStringLiteral("low"), QStringLiteral("credential-disabled"));
        return QJsonObject{{QStringLiteral("disabled"), true},
                           {QStringLiteral("sourceId"), sourceId},
                           {QStringLiteral("credentialId"), credentialId}};
    }

    sourceErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown source method"));
    return {};
}

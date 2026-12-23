// Internal implementation helpers (module-private).
#pragma once

#include "data_store.h"
#include "crypto.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <cmath>

namespace factoryguard::data_internal::risk {


constexpr int kMaxRuleLeaves = 64;
constexpr int kMaxRuleDepth = 4;
constexpr qint64 kMaxRuleWindowSeconds = 86400;
constexpr int kMaxRuleEvidenceIds = 64;

inline void riskErr(ProjectError& e, const QString& code, const QString& message, bool retryable = false) {
    e.code = code;
    e.message = message;
    e.retryable = retryable;
}

inline bool prep(sqlite3* db, const QString& sql, sqlite3_stmt** stmt) {
    return sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, stmt, nullptr) == SQLITE_OK;
}

inline QString colText(sqlite3_stmt* stmt, int col) {
    const auto* value = sqlite3_column_text(stmt, col);
    return value ? QString::fromUtf8(reinterpret_cast<const char*>(value)) : QString();
}

inline qint64 colInt(sqlite3_stmt* stmt, int col) { return sqlite3_column_int64(stmt, col); }

inline bool safeId(const QString& value, int minLength = 1, int maxLength = 128) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._:-]{0,127}$"));
    return value.size() >= minLength && value.size() <= maxLength && pattern.match(value).hasMatch();
}

inline bool safePointCode(const QString& value) {
    static const QRegularExpression pattern(QStringLiteral("^[a-z0-9](?:[a-z0-9_]{0,62}[a-z0-9])?$"));
    return value.size() >= 2 && value.size() <= 64 && pattern.match(value).hasMatch();
}

inline bool finiteDouble(const QJsonValue& value, double& out) {
    if (!value.isDouble()) return false;
    out = value.toDouble();
    return std::isfinite(out);
}

inline bool integerValue(const QJsonValue& value, qint64& out) {
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    if (!std::isfinite(number) || std::floor(number) != number
        || number < -9007199254740992.0 || number > 9007199254740992.0) {
        return false;
    }
    out = static_cast<qint64>(number);
    return true;
}

inline bool parseUtcTimestamp(const QString& text, QDateTime& out) {
    if (!(text.endsWith('Z') || text.endsWith(QStringLiteral("+00:00")))) return false;
    const QDateTime parsed = QDateTime::fromString(text, Qt::ISODateWithMs);
    if (!parsed.isValid()) return false;
    out = parsed.toUTC();
    return true;
}

inline QString isoString(const QDateTime& value) {
    return value.toUTC().toString(Qt::ISODateWithMs);
}

inline QString canonicalJson(const QJsonObject& object) {
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

inline bool integerParam(const QJsonObject& p, const QString& key, qint64 defaultValue,
                  qint64 minimum, qint64 maximum, qint64& out, ProjectError& e) {
    if (!p.contains(key) || p.value(key).isNull()) {
        out = defaultValue;
        return true;
    }
    const QJsonValue value = p.value(key);
    qint64 parsed = 0;
    bool ok = false;
    if (value.isDouble()) ok = integerValue(value, parsed);
    else if (value.isString()) parsed = value.toString().trimmed().toLongLong(&ok);
    if (!ok || parsed < minimum || parsed > maximum) {
        riskErr(e, QStringLiteral("BAD_REQUEST"), key + QStringLiteral(" is invalid"));
        return false;
    }
    out = parsed;
    return true;
}

inline bool rejectUnknownParams(const QJsonObject& p, const QSet<QString>& allowed, ProjectError& e) {
    for (auto it = p.begin(); it != p.end(); ++it) {
        if (!allowed.contains(it.key())) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("request contains an unsupported field"));
            return false;
        }
    }
    return true;
}

inline bool isSeverity(const QString& value) {
    return value == QStringLiteral("low") || value == QStringLiteral("medium")
        || value == QStringLiteral("high") || value == QStringLiteral("critical");
}

enum class RuleNodeKind { All, Any, CrossSource, Leaf };

struct RiskLeafSpec {
    QString path;
    bool isEvent = false;
    QString pointCode;
    QString eventType;
    QString sourceId;
    QString op;
    bool hasThreshold = false;
    double threshold = 0;
    bool hasValue = false;
    QJsonValue value;
    qint64 sustainSeconds = 0;
    qint64 windowSeconds = 60;
    int minSamples = 2;
    QString qualityPolicy = QStringLiteral("GOOD");
};

struct RiskNodeSpec {
    RuleNodeKind kind = RuleNodeKind::All;
    RiskLeafSpec leaf;
    QVector<RiskNodeSpec> children;
    QVector<RiskLeafSpec> crossLeaves;
    qint64 windowSeconds = 0;
};

struct RiskRuleSpec {
    QString ruleId;
    QString siteId;
    QString areaId;
    QString incidentType;
    QString severity;
    bool enabled = true;
    int version = 1;
    qint64 windowSeconds = 60;
    qint64 dedupWindowSeconds = 0;
    int leafCount = 0;
    qint64 maxSustainSeconds = 0;
    RiskNodeSpec root;
    QJsonObject definition;
    QString checksum;
};

struct RulePointInfo {
    QString sourceId;
    QString dataType;
    QString unit;
    qint64 maxLength = 0;
    QJsonArray enumValues;
};

inline bool loadRulePointInfos(sqlite3* db, const QString& siteId, const QString& areaId,
                        const QString& pointCode, const QString& sourceId,
                        QVector<RulePointInfo>& out) {
    const QString sql = sourceId.isEmpty()
        ? QStringLiteral(
              "SELECT sp.source_id,sp.data_type,sp.unit,sp.max_length,sp.enum_values_json "
              "FROM source_point sp JOIN source s ON s.id=sp.source_id "
              "WHERE s.site_id=? AND s.area_id=? AND sp.code=? ORDER BY sp.source_id")
        : QStringLiteral(
              "SELECT sp.source_id,sp.data_type,sp.unit,sp.max_length,sp.enum_values_json "
              "FROM source_point sp JOIN source s ON s.id=sp.source_id "
              "WHERE s.site_id=? AND s.area_id=? AND sp.code=? AND sp.source_id=? LIMIT 1");
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, sql, &stmt)) return false;
    sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, pointCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (!sourceId.isEmpty()) sqlite3_bind_text(stmt, 4, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        RulePointInfo info;
        info.sourceId = colText(stmt, 0);
        info.dataType = colText(stmt, 1);
        info.unit = sqlite3_column_type(stmt, 2) == SQLITE_NULL ? QString() : colText(stmt, 2);
        info.maxLength = sqlite3_column_type(stmt, 3) == SQLITE_NULL ? 0 : colInt(stmt, 3);
        info.enumValues = QJsonDocument::fromJson(colText(stmt, 4).toUtf8()).array();
        out.append(info);
    }
    sqlite3_finalize(stmt);
    return !out.isEmpty();
}

inline bool manifestDeclaresEvent(const QJsonObject& manifest, const QString& eventType) {
    for (const QJsonValue& value : manifest.value(QStringLiteral("eventMappings")).toArray()) {
        if (value.isObject() && value.toObject().value(QStringLiteral("eventType")).toString() == eventType)
            return true;
    }
    return false;
}

inline bool loadRuleEventSources(sqlite3* db, const QString& siteId, const QString& areaId,
                          const QString& eventType, const QString& sourceId, QStringList& out) {
    const QString sql = sourceId.isEmpty()
        ? QStringLiteral(
              "SELECT s.id,v.manifest_json FROM source s JOIN source_type_version v "
              "ON v.source_type=s.source_type AND v.version=s.source_type_version "
              "WHERE s.site_id=? AND s.area_id=? ORDER BY s.id")
        : QStringLiteral(
              "SELECT s.id,v.manifest_json FROM source s JOIN source_type_version v "
              "ON v.source_type=s.source_type AND v.version=s.source_type_version "
              "WHERE s.site_id=? AND s.area_id=? AND s.id=? LIMIT 1");
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, sql, &stmt)) return false;
    sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (!sourceId.isEmpty()) sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const QJsonDocument manifest = QJsonDocument::fromJson(colText(stmt, 1).toUtf8());
        if (manifest.isObject() && manifestDeclaresEvent(manifest.object(), eventType)) {
            out.append(colText(stmt, 0));
        }
    }
    sqlite3_finalize(stmt);
    return !out.isEmpty();
}

inline bool validateRuleScope(sqlite3* db, const QString& siteId, const QString& areaId, ProjectError& e) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, "SELECT 1 FROM site WHERE id=? AND status='ACTIVE' AND EXISTS "
                  "(SELECT 1 FROM area WHERE id=? AND site_id=? AND status='ACTIVE')", &stmt)) {
        riskErr(e, QStringLiteral("INTERNAL"), QStringLiteral("rule scope lookup failed"));
        return false;
    }
    sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    if (!ok) riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("site or area binding is invalid"));
    return ok;
}

inline bool parseLeafSpec(sqlite3* db, const QJsonObject& raw, const QString& path,
                   const QString& siteId, const QString& areaId, qint64 inheritedWindow,
                   bool requireSource, qint64 crossSustainOverride,
                   RiskLeafSpec& spec, QJsonObject& normalized, int& leafCount, ProjectError& e) {
    static const QSet<QString> allowed{
        QStringLiteral("pointCode"), QStringLiteral("eventType"), QStringLiteral("sourceId"),
        QStringLiteral("operator"), QStringLiteral("threshold"), QStringLiteral("value"),
        QStringLiteral("sustainSeconds"), QStringLiteral("windowSeconds"), QStringLiteral("minSamples"),
        QStringLiteral("qualityPolicy")
    };
    for (auto it = raw.begin(); it != raw.end(); ++it) {
        if (!allowed.contains(it.key())) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("rule leaf contains an unsupported field"));
            return false;
        }
    }
    const bool hasPoint = raw.contains(QStringLiteral("pointCode"));
    const bool hasEvent = raw.contains(QStringLiteral("eventType"));
    if (hasPoint == hasEvent) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"),
                QStringLiteral("rule leaf must declare exactly one of pointCode or eventType"));
        return false;
    }
    spec = RiskLeafSpec{};
    spec.path = path;
    spec.isEvent = hasEvent;
    if (hasPoint) {
        spec.pointCode = raw.value(QStringLiteral("pointCode")).toString();
        if (!safePointCode(spec.pointCode)) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("pointCode is invalid"));
            return false;
        }
    } else {
        spec.eventType = raw.value(QStringLiteral("eventType")).toString();
        if (!safeId(spec.eventType, 2, 64)) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("eventType is invalid"));
            return false;
        }
    }
    if (raw.contains(QStringLiteral("sourceId")) && !raw.value(QStringLiteral("sourceId")).isNull()) {
        if (!raw.value(QStringLiteral("sourceId")).isString()
            || !safeId(raw.value(QStringLiteral("sourceId")).toString())) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sourceId is invalid"));
            return false;
        }
        spec.sourceId = raw.value(QStringLiteral("sourceId")).toString();
    }
    if (requireSource && spec.sourceId.isEmpty()) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("cross_source_window conditions require sourceId"));
        return false;
    }

    QString operatorName = raw.value(QStringLiteral("operator")).toString();
    if (spec.isEvent) {
        if (operatorName.isEmpty()) operatorName = QStringLiteral("eq");
        if (operatorName != QStringLiteral("eq") && operatorName != QStringLiteral("neq")) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("event leaf operator is invalid"));
            return false;
        }
    } else {
        static const QSet<QString> operators{
            QStringLiteral("gt"), QStringLiteral("gte"), QStringLiteral("lt"), QStringLiteral("lte"),
            QStringLiteral("eq"), QStringLiteral("neq"), QStringLiteral("rate_gt"), QStringLiteral("rate_lt")
        };
        if (!operators.contains(operatorName)) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("rule operator is invalid"));
            return false;
        }
    }
    spec.op = operatorName;
    const bool rateOperator = operatorName == QStringLiteral("rate_gt")
        || operatorName == QStringLiteral("rate_lt");
    if (rateOperator && !raw.contains(QStringLiteral("minSamples"))) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"),
                QStringLiteral("rate operator requires minSamples"));
        return false;
    }
    if (!rateOperator && raw.contains(QStringLiteral("minSamples"))) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"),
                QStringLiteral("minSamples is only valid for rate operators"));
        return false;
    }
    spec.sustainSeconds = crossSustainOverride >= 0 ? crossSustainOverride : 0;
    if (raw.contains(QStringLiteral("sustainSeconds"))) {
        qint64 sustain = 0;
        if (!integerValue(raw.value(QStringLiteral("sustainSeconds")), sustain)
            || sustain < 0 || sustain > kMaxRuleWindowSeconds) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("sustainSeconds is invalid"));
            return false;
        }
        spec.sustainSeconds = sustain;
    }
    qint64 window = inheritedWindow;
    if (raw.contains(QStringLiteral("windowSeconds"))) {
        if (!integerValue(raw.value(QStringLiteral("windowSeconds")), window)
            || window < 1 || window > kMaxRuleWindowSeconds) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("windowSeconds is invalid"));
            return false;
        }
    }
    spec.windowSeconds = window;
    if (raw.contains(QStringLiteral("minSamples"))) {
        qint64 samples = 0;
        if (!integerValue(raw.value(QStringLiteral("minSamples")), samples) || samples < 2 || samples > 1000) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("minSamples is invalid"));
            return false;
        }
        spec.minSamples = static_cast<int>(samples);
    }
    if (raw.contains(QStringLiteral("qualityPolicy"))) {
        if (!raw.value(QStringLiteral("qualityPolicy")).isString()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("qualityPolicy must be a string"));
            return false;
        }
        spec.qualityPolicy = raw.value(QStringLiteral("qualityPolicy")).toString();
        if (spec.qualityPolicy != QStringLiteral("GOOD")
            && spec.qualityPolicy != QStringLiteral("GOOD_AND_UNCERTAIN")
            && spec.qualityPolicy != QStringLiteral("ANY")) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("qualityPolicy is invalid"));
            return false;
        }
    }

    const bool hasThreshold = raw.contains(QStringLiteral("threshold"));
    const bool hasValue = raw.contains(QStringLiteral("value"));
    if (hasThreshold && hasValue) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("rule leaf cannot specify both threshold and value"));
        return false;
    }
    if (hasThreshold) {
        if (!finiteDouble(raw.value(QStringLiteral("threshold")), spec.threshold)) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("threshold must be a finite number"));
            return false;
        }
        spec.hasThreshold = true;
    }
    if (hasValue) {
        spec.hasValue = true;
        spec.value = raw.value(QStringLiteral("value"));
    }

    QJsonObject normalizedLeaf;
    if (spec.isEvent) {
        if (spec.hasThreshold || raw.contains(QStringLiteral("minSamples"))) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("event leaf does not accept threshold or minSamples"));
            return false;
        }
        if (spec.op == QStringLiteral("neq") && !spec.hasValue) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("event neq requires a value"));
            return false;
        }
        if (spec.hasValue) {
            if (!spec.value.isString() || !isSeverity(spec.value.toString())) {
                riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("event value must be a severity"));
                return false;
            }
        }
        QStringList sources;
        if (!loadRuleEventSources(db, siteId, areaId, spec.eventType, spec.sourceId, sources)
            || sources.isEmpty()) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"),
                    QStringLiteral("eventType is not declared by any Source in this Site/Area"));
            return false;
        }
        normalizedLeaf.insert(QStringLiteral("eventType"), spec.eventType);
        normalizedLeaf.insert(QStringLiteral("operator"), spec.op);
        if (spec.hasValue) normalizedLeaf.insert(QStringLiteral("value"), spec.value);
        normalizedLeaf.insert(QStringLiteral("sustainSeconds"), static_cast<double>(spec.sustainSeconds));
        normalizedLeaf.insert(QStringLiteral("windowSeconds"), static_cast<double>(spec.windowSeconds));
    } else {
        QVector<RulePointInfo> infos;
        if (!loadRulePointInfos(db, siteId, areaId, spec.pointCode, spec.sourceId, infos)
            || infos.isEmpty()) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"),
                    QStringLiteral("pointCode is not declared by any Source in this Site/Area"));
            return false;
        }
        QSet<QString> types;
        for (const RulePointInfo& info : infos) types.insert(info.dataType);
        if (types.size() != 1) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"),
                    QStringLiteral("pointCode resolves to multiple data types; bind sourceId"));
            return false;
        }
        const QString dataType = infos.first().dataType;
        const bool numericOperator = spec.op == QStringLiteral("gt") || spec.op == QStringLiteral("gte")
            || spec.op == QStringLiteral("lt") || spec.op == QStringLiteral("lte")
            || spec.op == QStringLiteral("rate_gt") || spec.op == QStringLiteral("rate_lt");
        if (numericOperator) {
            if (dataType != QStringLiteral("number") && dataType != QStringLiteral("integer")) {
                riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("numeric operator requires a numeric point"));
                return false;
            }
            if (!spec.hasThreshold || spec.hasValue) {
                riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("numeric operator requires threshold"));
                return false;
            }
        } else {
            if (!spec.hasThreshold && !spec.hasValue) {
                riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("eq/neq requires threshold or value"));
                return false;
            }
            if (spec.hasThreshold) {
                if (dataType != QStringLiteral("number") && dataType != QStringLiteral("integer")) {
                    riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("numeric threshold requires a numeric point"));
                    return false;
                }
            } else if (spec.value.isDouble()) {
                if (dataType != QStringLiteral("number") && dataType != QStringLiteral("integer")) {
                    riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("numeric value requires a numeric point"));
                    return false;
                }
            } else if (spec.value.isBool()) {
                if (dataType != QStringLiteral("boolean")) {
                    riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("boolean value requires a boolean point"));
                    return false;
                }
            } else if (spec.value.isString()) {
                if (dataType != QStringLiteral("string")) {
                    riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("string value requires a string point"));
                    return false;
                }
                const qint64 maxLength = infos.first().maxLength > 0 ? infos.first().maxLength : 1024;
                if (spec.value.toString().size() > maxLength
                    || (!infos.first().enumValues.isEmpty() && !infos.first().enumValues.contains(spec.value))) {
                    riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("value does not match point schema"));
                    return false;
                }
            } else {
                riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("value type is invalid"));
                return false;
            }
        }
        normalizedLeaf.insert(QStringLiteral("pointCode"), spec.pointCode);
        normalizedLeaf.insert(QStringLiteral("operator"), spec.op);
        if (spec.hasThreshold) normalizedLeaf.insert(QStringLiteral("threshold"), spec.threshold);
        if (spec.hasValue) normalizedLeaf.insert(QStringLiteral("value"), spec.value);
        normalizedLeaf.insert(QStringLiteral("sustainSeconds"), static_cast<double>(spec.sustainSeconds));
        normalizedLeaf.insert(QStringLiteral("windowSeconds"), static_cast<double>(spec.windowSeconds));
        normalizedLeaf.insert(QStringLiteral("qualityPolicy"), spec.qualityPolicy);
        if (spec.op == QStringLiteral("rate_gt") || spec.op == QStringLiteral("rate_lt")) {
            normalizedLeaf.insert(QStringLiteral("minSamples"), spec.minSamples);
        }
    }
    if (!spec.sourceId.isEmpty()) normalizedLeaf.insert(QStringLiteral("sourceId"), spec.sourceId);
    if (++leafCount > kMaxRuleLeaves) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("rule contains too many leaves"));
        return false;
    }
    normalized = normalizedLeaf;
    return true;
}

inline bool parseCrossNode(sqlite3* db, const QJsonObject& raw, const QString& path,
                    const QString& siteId, const QString& areaId,
                    qint64 inheritedWindow, int& leafCount, RiskNodeSpec& out,
                    QJsonObject& normalized, ProjectError& e) {
    static const QSet<QString> allowed{
        QStringLiteral("operator"), QStringLiteral("conditions"), QStringLiteral("windowSeconds"),
        QStringLiteral("sustainSeconds")
    };
    for (auto it = raw.begin(); it != raw.end(); ++it) {
        if (!allowed.contains(it.key())) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("cross_source_window contains an unsupported field"));
            return false;
        }
    }
    if (raw.value(QStringLiteral("operator")).toString() != QStringLiteral("cross_source_window")) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("cross_source_window operator is invalid"));
        return false;
    }
    const QJsonArray conditions = raw.value(QStringLiteral("conditions")).toArray();
    if (!raw.value(QStringLiteral("conditions")).isArray() || conditions.size() != 2) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("cross_source_window requires exactly two conditions"));
        return false;
    }
    qint64 window = inheritedWindow;
    if (raw.contains(QStringLiteral("windowSeconds"))) {
        if (!integerValue(raw.value(QStringLiteral("windowSeconds")), window)
            || window < 1 || window > kMaxRuleWindowSeconds) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("cross_source_window windowSeconds is invalid"));
            return false;
        }
    }
    qint64 sustainOverride = -1;
    if (raw.contains(QStringLiteral("sustainSeconds"))) {
        if (!integerValue(raw.value(QStringLiteral("sustainSeconds")), sustainOverride)
            || sustainOverride < 0 || sustainOverride > kMaxRuleWindowSeconds) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("cross_source_window sustainSeconds is invalid"));
            return false;
        }
    }
    out = RiskNodeSpec{};
    out.kind = RuleNodeKind::CrossSource;
    out.windowSeconds = window;
    QJsonArray normalizedConditions;
    QSet<QString> sources;
    for (qsizetype index = 0; index < conditions.size(); ++index) {
        if (!conditions.at(index).isObject()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("cross_source_window condition must be an object"));
            return false;
        }
        const QJsonObject condition = conditions.at(index).toObject();
        if (condition.contains(QStringLiteral("all")) || condition.contains(QStringLiteral("any"))
            || condition.value(QStringLiteral("operator")).toString() == QStringLiteral("cross_source_window")) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("cross_source_window only accepts leaf conditions"));
            return false;
        }
        RiskLeafSpec leaf;
        QJsonObject normalizedLeaf;
        const QString leafPath = path + QStringLiteral(".c%1").arg(index);
        if (!parseLeafSpec(db, condition, leafPath, siteId, areaId, inheritedWindow, true, sustainOverride,
                           leaf, normalizedLeaf, leafCount, e)) {
            return false;
        }
        if (sources.contains(leaf.sourceId)) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("cross_source_window requires distinct Sources"));
            return false;
        }
        sources.insert(leaf.sourceId);
        out.crossLeaves.append(leaf);
        normalizedConditions.append(normalizedLeaf);
    }
    normalized = QJsonObject{{QStringLiteral("operator"), QStringLiteral("cross_source_window")},
                             {QStringLiteral("windowSeconds"), static_cast<double>(window)},
                             {QStringLiteral("conditions"), normalizedConditions}};
    return true;
}

inline bool parseConditionArray(sqlite3* db, const QJsonArray& array, const QString& prefix,
                         const QString& siteId, const QString& areaId,
                         qint64 inheritedWindow, int depth, int& leafCount,
                         QVector<RiskNodeSpec>& out, QJsonArray& normalized, ProjectError& e) {
    if (array.isEmpty() || array.size() > kMaxRuleLeaves) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("condition array must contain 1 to 64 items"));
        return false;
    }
    if (depth > kMaxRuleDepth) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("rule nesting is too deep"));
        return false;
    }
    for (qsizetype index = 0; index < array.size(); ++index) {
        if (!array.at(index).isObject()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("rule condition must be an object"));
            return false;
        }
        const QJsonObject item = array.at(index).toObject();
        const QString path = prefix + QStringLiteral(".%1").arg(index);
        RiskNodeSpec node;
        QJsonObject normalizedItem;
        if (item.contains(QStringLiteral("all")) || item.contains(QStringLiteral("any"))) {
            if (item.contains(QStringLiteral("all")) && item.contains(QStringLiteral("any"))) {
                riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("rule node cannot contain both all and any"));
                return false;
            }
            const QString key = item.contains(QStringLiteral("all")) ? QStringLiteral("all") : QStringLiteral("any");
            for (auto it = item.begin(); it != item.end(); ++it) {
                if (it.key() != key) {
                    riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("logical node contains an unsupported field"));
                    return false;
                }
            }
            if (!item.value(key).isArray()) {
                riskErr(e, QStringLiteral("BAD_REQUEST"), key + QStringLiteral(" must be an array"));
                return false;
            }
            node.kind = key == QStringLiteral("all") ? RuleNodeKind::All : RuleNodeKind::Any;
            QJsonArray normalizedChildren;
            if (!parseConditionArray(db, item.value(key).toArray(), path, siteId, areaId,
                                     inheritedWindow, depth + 1,
                                     leafCount, node.children, normalizedChildren, e)) {
                return false;
            }
            normalizedItem.insert(key, normalizedChildren);
        } else if (item.value(QStringLiteral("operator")).toString() == QStringLiteral("cross_source_window")
                   || item.contains(QStringLiteral("cross_source_window"))) {
            QJsonObject crossItem = item;
            if (item.contains(QStringLiteral("cross_source_window"))) {
                for (auto it = item.begin(); it != item.end(); ++it) {
                    if (it.key() != QStringLiteral("cross_source_window")) {
                        riskErr(e, QStringLiteral("BAD_REQUEST"),
                                QStringLiteral("cross_source_window wrapper contains an unsupported field"));
                        return false;
                    }
                }
                if (!item.value(QStringLiteral("cross_source_window")).isObject()) {
                    riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("cross_source_window must be an object"));
                    return false;
                }
                crossItem = item.value(QStringLiteral("cross_source_window")).toObject();
                if (!crossItem.contains(QStringLiteral("operator")))
                    crossItem.insert(QStringLiteral("operator"), QStringLiteral("cross_source_window"));
                if (!crossItem.contains(QStringLiteral("windowSeconds")))
                    crossItem.insert(QStringLiteral("windowSeconds"), static_cast<double>(inheritedWindow));
            }
            if (!parseCrossNode(db, crossItem, path, siteId, areaId, inheritedWindow,
                                leafCount, node, normalizedItem, e))
                return false;
        } else {
            RiskLeafSpec leaf;
            if (!parseLeafSpec(db, item, path, siteId, areaId, inheritedWindow, false, -1,
                               leaf, normalizedItem, leafCount, e))
                return false;
            node.kind = RuleNodeKind::Leaf;
            node.leaf = leaf;
        }
        out.append(node);
        normalized.append(normalizedItem);
    }
    return true;
}

inline void collectRuleStats(const RiskNodeSpec& node, int& leaves, qint64& maxSustain) {
    if (node.kind == RuleNodeKind::Leaf) {
        ++leaves;
        maxSustain = std::max(maxSustain, node.leaf.sustainSeconds);
        return;
    }
    if (node.kind == RuleNodeKind::CrossSource) {
        for (const RiskLeafSpec& leaf : node.crossLeaves) {
            ++leaves;
            maxSustain = std::max(maxSustain, leaf.sustainSeconds);
        }
        return;
    }
    for (const RiskNodeSpec& child : node.children) collectRuleStats(child, leaves, maxSustain);
}

inline bool parseRiskRule(sqlite3* db, const QJsonObject& input, RiskRuleSpec& spec, ProjectError& e) {
    static const QSet<QString> allowed{
        QStringLiteral("ruleId"), QStringLiteral("version"), QStringLiteral("siteId"),
        QStringLiteral("areaId"), QStringLiteral("enabled"), QStringLiteral("windowSeconds"),
        QStringLiteral("incidentType"), QStringLiteral("severity"), QStringLiteral("dedupWindowSeconds"),
        QStringLiteral("all"), QStringLiteral("any"), QStringLiteral("operator"),
        QStringLiteral("conditions"), QStringLiteral("cross_source_window")
    };
    for (auto it = input.begin(); it != input.end(); ++it) {
        if (!allowed.contains(it.key())) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("rule contains an unsupported field"));
            return false;
        }
    }
    spec = RiskRuleSpec{};
    spec.ruleId = input.value(QStringLiteral("ruleId")).toString();
    spec.siteId = input.value(QStringLiteral("siteId")).toString();
    spec.areaId = input.value(QStringLiteral("areaId")).toString();
    spec.incidentType = input.value(QStringLiteral("incidentType")).toString();
    spec.severity = input.value(QStringLiteral("severity")).toString();
    if (!safeId(spec.ruleId, 2, 64) || !safeId(spec.siteId) || !safeId(spec.areaId)) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("ruleId, siteId or areaId is invalid"));
        return false;
    }
    if (!safeId(spec.incidentType, 2, 64) || !isSeverity(spec.severity)) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("incidentType or severity is invalid"));
        return false;
    }
    if (!validateRuleScope(db, spec.siteId, spec.areaId, e)) return false;

    qint64 version = 1;
    if (input.contains(QStringLiteral("version"))) {
        if (!integerValue(input.value(QStringLiteral("version")), version)
            || version < 1 || version > 1000000) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("version must be a positive integer"));
            return false;
        }
    }
    spec.version = static_cast<int>(version);
    if (input.contains(QStringLiteral("enabled"))) {
        if (!input.value(QStringLiteral("enabled")).isBool()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("enabled must be a boolean"));
            return false;
        }
        spec.enabled = input.value(QStringLiteral("enabled")).toBool();
    }
    qint64 window = 0;
    if (!integerValue(input.value(QStringLiteral("windowSeconds")), window)
        || window < 1 || window > kMaxRuleWindowSeconds) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("windowSeconds must be 1 to 86400"));
        return false;
    }
    spec.windowSeconds = window;
    qint64 dedupWindow = 0;
    if (input.contains(QStringLiteral("dedupWindowSeconds"))) {
        if (!integerValue(input.value(QStringLiteral("dedupWindowSeconds")), dedupWindow)
            || dedupWindow < 0 || dedupWindow > kMaxRuleWindowSeconds) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("dedupWindowSeconds is invalid"));
            return false;
        }
    }
    spec.dedupWindowSeconds = dedupWindow;

    const bool hasAll = input.contains(QStringLiteral("all"));
    const bool hasAny = input.contains(QStringLiteral("any"));
    const bool hasTopCross = input.contains(QStringLiteral("operator")) || input.contains(QStringLiteral("conditions"));
    const bool hasWrappedCross = input.contains(QStringLiteral("cross_source_window"));
    const int rootCount = (hasAll ? 1 : 0) + (hasAny ? 1 : 0) + (hasTopCross ? 1 : 0) + (hasWrappedCross ? 1 : 0);
    if (rootCount != 1) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("rule must contain exactly one root condition"));
        return false;
    }

    int leafCount = 0;
    QJsonObject normalizedDefinition{
        {QStringLiteral("ruleId"), spec.ruleId},
        {QStringLiteral("version"), spec.version},
        {QStringLiteral("siteId"), spec.siteId},
        {QStringLiteral("areaId"), spec.areaId},
        {QStringLiteral("enabled"), spec.enabled},
        {QStringLiteral("windowSeconds"), static_cast<double>(spec.windowSeconds)},
        {QStringLiteral("incidentType"), spec.incidentType},
        {QStringLiteral("severity"), spec.severity},
        {QStringLiteral("dedupWindowSeconds"), static_cast<double>(spec.dedupWindowSeconds)}
    };
    if (hasAll || hasAny) {
        const QString key = hasAll ? QStringLiteral("all") : QStringLiteral("any");
        if (!input.value(key).isArray()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), key + QStringLiteral(" must be an array"));
            return false;
        }
        spec.root = RiskNodeSpec{};
        spec.root.kind = key == QStringLiteral("all") ? RuleNodeKind::All : RuleNodeKind::Any;
        QJsonArray normalizedChildren;
        if (!parseConditionArray(db, input.value(key).toArray(), QStringLiteral("r"), spec.siteId,
                                 spec.areaId, spec.windowSeconds,
                                 1, leafCount, spec.root.children, normalizedChildren, e)) {
            return false;
        }
        normalizedDefinition.insert(key, normalizedChildren);
    } else if (hasWrappedCross) {
        if (!input.value(QStringLiteral("cross_source_window")).isObject()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("cross_source_window must be an object"));
            return false;
        }
        QJsonObject cross = input.value(QStringLiteral("cross_source_window")).toObject();
        if (!cross.contains(QStringLiteral("operator")))
            cross.insert(QStringLiteral("operator"), QStringLiteral("cross_source_window"));
        if (!cross.contains(QStringLiteral("windowSeconds")))
            cross.insert(QStringLiteral("windowSeconds"), static_cast<double>(spec.windowSeconds));
        QJsonObject normalizedCross;
        if (!parseCrossNode(db, cross, QStringLiteral("r"), spec.siteId, spec.areaId,
                            spec.windowSeconds, leafCount,
                            spec.root, normalizedCross, e)) return false;
        normalizedDefinition.insert(QStringLiteral("cross_source_window"), normalizedCross);
    } else {
        QJsonObject cross;
        cross.insert(QStringLiteral("operator"), input.value(QStringLiteral("operator")));
        cross.insert(QStringLiteral("conditions"), input.value(QStringLiteral("conditions")));
        if (!cross.value(QStringLiteral("conditions")).isArray()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("conditions must be an array"));
            return false;
        }
        QJsonObject normalizedCross;
        if (!parseCrossNode(db, cross, QStringLiteral("r"), spec.siteId, spec.areaId,
                            spec.windowSeconds, leafCount,
                            spec.root, normalizedCross, e)) return false;
        normalizedDefinition.insert(QStringLiteral("cross_source_window"), normalizedCross);
    }

    int collectedLeaves = 0;
    qint64 maxSustain = 0;
    collectRuleStats(spec.root, collectedLeaves, maxSustain);
    if (collectedLeaves != leafCount || leafCount < 1 || leafCount > kMaxRuleLeaves) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("rule leaf count is invalid"));
        return false;
    }
    spec.leafCount = leafCount;
    spec.maxSustainSeconds = maxSustain;
    spec.definition = normalizedDefinition;
    spec.checksum = fgSha256Hex(canonicalJson(normalizedDefinition).toUtf8());
    return true;
}

struct RuleSummary {
    QString ruleId;
    QString siteId;
    QString areaId;
    int version = 0;
    bool enabled = false;
    QString createdBy;
    QString createdAt;
    QString updatedAt;
    QString versionCreatedAt;
    QString checksum;
    int leafCount = 0;
    QString incidentType;
    QString severity;
    qint64 windowSeconds = 0;
    qint64 dedupWindowSeconds = 0;
    QJsonObject definition;
};

inline bool loadRuleSummary(sqlite3* db, const QString& ruleId, RuleSummary& out) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db,
              "SELECT r.rule_id,r.site_id,r.area_id,r.current_version,r.enabled,r.created_by,r.created_at,r.updated_at,"
              "v.definition_json,v.checksum,v.leaf_count,v.incident_type,v.severity,v.window_seconds,"
              "v.dedup_window_seconds,v.created_at "
              "FROM risk_rule r JOIN risk_rule_version v ON v.rule_id=r.rule_id AND v.version=r.current_version "
              "WHERE r.rule_id=?",
              &stmt)) return false;
    sqlite3_bind_text(stmt, 1, ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    if (found) {
        out.ruleId = colText(stmt, 0);
        out.siteId = colText(stmt, 1);
        out.areaId = colText(stmt, 2);
        out.version = static_cast<int>(colInt(stmt, 3));
        out.enabled = sqlite3_column_int(stmt, 4) == 1;
        out.createdBy = colText(stmt, 5);
        out.createdAt = colText(stmt, 6);
        out.updatedAt = colText(stmt, 7);
        out.definition = QJsonDocument::fromJson(colText(stmt, 8).toUtf8()).object();
        out.checksum = colText(stmt, 9);
        out.leafCount = static_cast<int>(colInt(stmt, 10));
        out.incidentType = colText(stmt, 11);
        out.severity = colText(stmt, 12);
        out.windowSeconds = colInt(stmt, 13);
        out.dedupWindowSeconds = colInt(stmt, 14);
        out.versionCreatedAt = colText(stmt, 15);
    }
    sqlite3_finalize(stmt);
    return found;
}

inline QJsonObject ruleSummaryJson(const RuleSummary& rule) {
    return QJsonObject{
        {QStringLiteral("ruleId"), rule.ruleId},
        {QStringLiteral("version"), rule.version},
        {QStringLiteral("siteId"), rule.siteId},
        {QStringLiteral("areaId"), rule.areaId},
        {QStringLiteral("enabled"), rule.enabled},
        {QStringLiteral("incidentType"), rule.incidentType},
        {QStringLiteral("severity"), rule.severity},
        {QStringLiteral("windowSeconds"), static_cast<double>(rule.windowSeconds)},
        {QStringLiteral("dedupWindowSeconds"), static_cast<double>(rule.dedupWindowSeconds)},
        {QStringLiteral("leafCount"), rule.leafCount},
        {QStringLiteral("checksum"), rule.checksum},
        {QStringLiteral("createdBy"), rule.createdBy},
        {QStringLiteral("createdAt"), rule.createdAt},
        {QStringLiteral("updatedAt"), rule.updatedAt},
        {QStringLiteral("versionCreatedAt"), rule.versionCreatedAt},
        {QStringLiteral("definition"), rule.definition}
    };
}

struct RuleState {
    bool exists = false;
    int version = 0;
    bool active = false;
    QString conditionStartedAt;
    QString lastEvaluatedAt;
    QString lastTriggeredAt;
    QString contextHash;
    QString leafStateJson = QStringLiteral("{}");
    qint64 triggerSequence = 0;
    qint64 evaluationCount = 0;
    qint64 dedupCount = 0;
    double averageEvaluationLatencyMs = 0;
    QString lastErrorCode;
    qint64 recoveryFailures = 0;
    QString updatedAt;
};

inline bool loadRuleState(sqlite3* db, const QString& ruleId, RuleState& out) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db,
              "SELECT version,active,condition_started_at,last_evaluated_at,last_triggered_at,"
              "context_hash,leaf_state_json,trigger_sequence,evaluation_count,dedup_count,"
              "average_evaluation_latency_ms,last_error_code,recovery_failures,updated_at "
              "FROM risk_rule_state WHERE rule_id=?",
              &stmt)) return false;
    sqlite3_bind_text(stmt, 1, ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    if (found) {
        out.exists = true;
        out.version = static_cast<int>(colInt(stmt, 0));
        out.active = sqlite3_column_int(stmt, 1) == 1;
        out.conditionStartedAt = sqlite3_column_type(stmt, 2) == SQLITE_NULL ? QString() : colText(stmt, 2);
        out.lastEvaluatedAt = sqlite3_column_type(stmt, 3) == SQLITE_NULL ? QString() : colText(stmt, 3);
        out.lastTriggeredAt = sqlite3_column_type(stmt, 4) == SQLITE_NULL ? QString() : colText(stmt, 4);
        out.contextHash = colText(stmt, 5);
        out.leafStateJson = colText(stmt, 6);
        out.triggerSequence = colInt(stmt, 7);
        out.evaluationCount = colInt(stmt, 8);
        out.dedupCount = colInt(stmt, 9);
        out.averageEvaluationLatencyMs = sqlite3_column_double(stmt, 10);
        out.lastErrorCode = sqlite3_column_type(stmt, 11) == SQLITE_NULL ? QString() : colText(stmt, 11);
        out.recoveryFailures = colInt(stmt, 12);
        out.updatedAt = colText(stmt, 13);
    }
    sqlite3_finalize(stmt);
    return found;
}

inline qint64 stateMaxAgeSeconds(const RiskRuleSpec& spec) {
    bool ok = false;
    const qint64 configured = qEnvironmentVariable("FG_RISK_STATE_MAX_AGE_SECONDS").trimmed().toLongLong(&ok);
    if (ok && configured > 0) return configured;
    return std::max<qint64>(60, spec.windowSeconds * 2 + spec.maxSustainSeconds);
}

inline QJsonObject ruleStateJson(const RuleSummary& rule, const RuleState& state, const RiskRuleSpec& spec) {
    bool stale = false;
    if (state.exists) {
        QDateTime evaluated;
        if (!parseUtcTimestamp(state.lastEvaluatedAt, evaluated)
            || QDateTime::currentDateTimeUtc().secsTo(evaluated) > stateMaxAgeSeconds(spec)
            || evaluated.secsTo(QDateTime::currentDateTimeUtc()) > stateMaxAgeSeconds(spec)) {
            stale = true;
        }
    }
    QJsonObject leafState = QJsonDocument::fromJson(state.leafStateJson.toUtf8()).object();
    return QJsonObject{
        {QStringLiteral("ruleId"), rule.ruleId},
        {QStringLiteral("siteId"), rule.siteId},
        {QStringLiteral("areaId"), rule.areaId},
        {QStringLiteral("version"), state.exists ? state.version : rule.version},
        {QStringLiteral("active"), state.active && !stale},
        {QStringLiteral("storedActive"), state.active},
        {QStringLiteral("stale"), stale},
        {QStringLiteral("conditionStartedAt"), state.conditionStartedAt.isEmpty()
             ? QJsonValue(QJsonValue::Null) : QJsonValue(state.conditionStartedAt)},
        {QStringLiteral("lastEvaluatedAt"), state.lastEvaluatedAt.isEmpty()
             ? QJsonValue(QJsonValue::Null) : QJsonValue(state.lastEvaluatedAt)},
        {QStringLiteral("lastTriggeredAt"), state.lastTriggeredAt.isEmpty()
             ? QJsonValue(QJsonValue::Null) : QJsonValue(state.lastTriggeredAt)},
        {QStringLiteral("contextHash"), state.contextHash},
        {QStringLiteral("leafState"), leafState},
        {QStringLiteral("triggerSequence"), static_cast<double>(state.triggerSequence)},
        {QStringLiteral("evaluationCount"), static_cast<double>(state.evaluationCount)},
        {QStringLiteral("dedupCount"), static_cast<double>(state.dedupCount)},
        {QStringLiteral("averageEvaluationLatencyMs"), state.averageEvaluationLatencyMs},
        {QStringLiteral("lastErrorCode"), state.lastErrorCode.isEmpty()
             ? QJsonValue(QJsonValue::Null) : QJsonValue(state.lastErrorCode)},
        {QStringLiteral("recoveryFailures"), static_cast<double>(state.recoveryFailures)},
        {QStringLiteral("updatedAt"), state.updatedAt.isEmpty()
             ? QJsonValue(QJsonValue::Null) : QJsonValue(state.updatedAt)}
    };
}

inline bool areaBelongsToSite(sqlite3* db, const QString& areaId, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, "SELECT 1 FROM area WHERE id=? AND site_id=? AND status='ACTIVE'", &stmt)) return false;
    sqlite3_bind_text(stmt, 1, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

inline bool qualityAllowed(const QString& policy, const QString& quality) {
    if (policy == QStringLiteral("ANY")) return true;
    if (policy == QStringLiteral("GOOD_AND_UNCERTAIN"))
        return quality == QStringLiteral("GOOD") || quality == QStringLiteral("UNCERTAIN");
    return quality == QStringLiteral("GOOD");
}

inline bool compareNumeric(double lhs, const QString& op, double rhs) {
    if (op == QStringLiteral("gt") || op == QStringLiteral("rate_gt")) return lhs > rhs;
    if (op == QStringLiteral("gte")) return lhs >= rhs;
    if (op == QStringLiteral("lt") || op == QStringLiteral("rate_lt")) return lhs < rhs;
    if (op == QStringLiteral("lte")) return lhs <= rhs;
    if (op == QStringLiteral("eq")) return std::fabs(lhs - rhs) <= 1e-12;
    if (op == QStringLiteral("neq")) return std::fabs(lhs - rhs) > 1e-12;
    return false;
}

struct LeafEvalResult {
    bool allowed = false; // comparison is true ignoring sustain
    bool sustained = false;
    QString firstSatisfiedAt;
    QString lastEvidenceAt;
    QDateTime evidenceTime;
    QStringList sourceIds;
    QStringList sampleIds;
    QStringList eventIds;
};

struct NodeEvalResult {
    bool satisfied = false;
    bool active = false;
    QString firstSatisfiedAt;
    QJsonObject leafStates;
    QStringList sourceIds;
    QStringList sampleIds;
    QStringList eventIds;
};

inline void appendUnique(QStringList& target, const QString& value) {
    if (value.isEmpty() || target.contains(value) || target.size() >= kMaxRuleEvidenceIds) return;
    target.append(value);
}

inline void appendUniqueSorted(QStringList& target, const QStringList& values) {
    QSet<QString> set;
    for (const QString& value : target) set.insert(value);
    for (const QString& value : values) set.insert(value);
    target = QStringList(set.cbegin(), set.cend());
    std::sort(target.begin(), target.end());
    if (target.size() > kMaxRuleEvidenceIds) target = target.mid(0, kMaxRuleEvidenceIds);
}

inline QJsonArray stringArray(const QStringList& values) {
    QJsonArray out;
    for (const QString& value : values) out.append(value);
    return out;
}

inline QStringList latestSourceList(sqlite3* db, const QString& siteId, const QString& areaId, const QString& pointCode) {
    QStringList sources;
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db,
              "SELECT DISTINCT sp.source_id FROM source_point sp JOIN source s ON s.id=sp.source_id "
              "WHERE s.site_id=? AND s.area_id=? AND sp.code=? ORDER BY sp.source_id LIMIT 500",
              &stmt)) return sources;
    sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, pointCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(stmt) == SQLITE_ROW) sources.append(colText(stmt, 0));
    sqlite3_finalize(stmt);
    return sources;
}

inline QStringList eventSourceList(sqlite3* db, const QString& siteId, const QString& areaId, const QString& eventType) {
    QStringList sources;
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db,
              "SELECT s.id,v.manifest_json FROM source s JOIN source_type_version v "
              "ON v.source_type=s.source_type AND v.version=s.source_type_version "
              "WHERE s.site_id=? AND s.area_id=? ORDER BY s.id LIMIT 500",
              &stmt)) return sources;
    sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const QJsonDocument manifest = QJsonDocument::fromJson(colText(stmt, 1).toUtf8());
        if (manifest.isObject() && manifestDeclaresEvent(manifest.object(), eventType))
            sources.append(colText(stmt, 0));
    }
    sqlite3_finalize(stmt);
    return sources;
}

inline bool parseNumericSample(sqlite3_stmt* stmt, int column, double& out) {
    if (sqlite3_column_type(stmt, column) == SQLITE_NULL) return false;
    out = sqlite3_column_double(stmt, column);
    return std::isfinite(out);
}

inline LeafEvalResult evaluateTelemetryLeafForSource(sqlite3* db, const RiskLeafSpec& leaf,
                                               const QString& sourceId, const QDateTime& evalTime) {
    LeafEvalResult result;
    const QString windowStart = isoString(evalTime.addSecs(-leaf.windowSeconds));
    const QString evalText = isoString(evalTime);
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db,
              "SELECT id,observed_at,value_type,numeric_value,text_value,boolean_value,quality "
              "FROM telemetry_sample WHERE source_id=? AND point_code=? AND observed_at>=? AND observed_at<=? "
              "ORDER BY observed_at DESC,id DESC LIMIT 1",
              &stmt)) return result;
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, leaf.pointCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, windowStart.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, evalText.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool hasSample = sqlite3_step(stmt) == SQLITE_ROW;
    QString sampleId;
    QString observedAt;
    QString valueType;
    QString quality;
    double numericValue = 0;
    bool hasNumeric = false;
    QString textValue;
    bool hasText = false;
    bool booleanValue = false;
    bool hasBoolean = false;
    if (hasSample) {
        sampleId = colText(stmt, 0);
        observedAt = colText(stmt, 1);
        valueType = colText(stmt, 2);
        hasNumeric = parseNumericSample(stmt, 3, numericValue);
        hasText = sqlite3_column_type(stmt, 4) != SQLITE_NULL;
        if (hasText) textValue = colText(stmt, 4);
        hasBoolean = sqlite3_column_type(stmt, 5) != SQLITE_NULL;
        booleanValue = hasBoolean && sqlite3_column_int(stmt, 5) != 0;
        quality = colText(stmt, 6);
    }
    sqlite3_finalize(stmt);
    if (!hasSample || !qualityAllowed(leaf.qualityPolicy, quality)) return result;

    const bool rate = leaf.op == QStringLiteral("rate_gt") || leaf.op == QStringLiteral("rate_lt");
    if (rate) {
        stmt = nullptr;
        if (!prep(db,
                  "SELECT id,observed_at,numeric_value,quality FROM telemetry_sample "
                  "WHERE source_id=? AND point_code=? AND observed_at>=? AND observed_at<=? "
                  "AND numeric_value IS NOT NULL ORDER BY observed_at ASC,id ASC LIMIT 1000",
                  &stmt)) return result;
        sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, leaf.pointCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, windowStart.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, evalText.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        QVector<QPair<double, double>> points;
        QStringList sampleIds;
        QDateTime latestObserved;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QString rowQuality = colText(stmt, 3);
            if (!qualityAllowed(leaf.qualityPolicy, rowQuality)) continue;
            const QDateTime observed = QDateTime::fromString(colText(stmt, 1), Qt::ISODateWithMs).toUTC();
            if (!observed.isValid()) continue;
            points.append({static_cast<double>(observed.toMSecsSinceEpoch()) / 60000.0,
                           sqlite3_column_double(stmt, 2)});
            appendUnique(sampleIds, colText(stmt, 0));
            latestObserved = observed;
        }
        sqlite3_finalize(stmt);
        if (points.size() < leaf.minSamples) return result;
        double sumX = 0, sumY = 0;
        for (const auto& point : points) {
            sumX += point.first;
            sumY += point.second;
        }
        const double n = static_cast<double>(points.size());
        const double meanX = sumX / n;
        const double meanY = sumY / n;
        double covariance = 0, variance = 0;
        for (const auto& point : points) {
            const double dx = point.first - meanX;
            covariance += dx * (point.second - meanY);
            variance += dx * dx;
        }
        if (variance <= 0) return result;
        const double slope = covariance / variance;
        if (!compareNumeric(slope, leaf.op, leaf.threshold)) return result;
        result.allowed = true;
        result.lastEvidenceAt = isoString(latestObserved);
        result.evidenceTime = latestObserved;
        result.sourceIds.append(sourceId);
        result.sampleIds = sampleIds;
        return result;
    }

    bool comparison = false;
    if (leaf.hasThreshold) {
        if (!hasNumeric) return result;
        comparison = compareNumeric(numericValue, leaf.op, leaf.threshold);
    } else if (leaf.hasValue) {
        if (leaf.value.isDouble()) {
            if (!hasNumeric) return result;
            comparison = compareNumeric(numericValue, leaf.op, leaf.value.toDouble());
        } else if (leaf.value.isBool()) {
            if (!hasBoolean) return result;
            const bool equal = booleanValue == leaf.value.toBool();
            comparison = leaf.op == QStringLiteral("eq") ? equal : !equal;
        } else if (leaf.value.isString()) {
            if (!hasText) return result;
            const bool equal = textValue == leaf.value.toString();
            comparison = leaf.op == QStringLiteral("eq") ? equal : !equal;
        }
    }
    if (!comparison) return result;
    result.allowed = true;
    result.lastEvidenceAt = observedAt;
    result.evidenceTime = QDateTime::fromString(observedAt, Qt::ISODateWithMs).toUTC();
    result.sourceIds.append(sourceId);
    if (!sampleId.isEmpty()) result.sampleIds.append(sampleId);
    Q_UNUSED(valueType);
    return result;
}

inline LeafEvalResult evaluateEventLeafForSource(sqlite3* db, const RiskLeafSpec& leaf,
                                          const QString& siteId, const QString& areaId,
                                          const QString& sourceId, const QDateTime& evalTime) {
    LeafEvalResult result;
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db,
              "SELECT id,severity,effective_event_time FROM standard_event_v3 "
              "WHERE site_id=? AND area_id=? AND source_id=? AND event_type=? "
              "AND effective_event_time>=? AND effective_event_time<=? "
              "ORDER BY effective_event_time DESC,created_at DESC,id DESC LIMIT 1",
              &stmt)) return result;
    const QString windowStart = isoString(evalTime.addSecs(-leaf.windowSeconds));
    sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, leaf.eventType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, windowStart.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, isoString(evalTime).toUtf8().constData(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const QString eventId = colText(stmt, 0);
        const QString severity = colText(stmt, 1);
        const QString effectiveTime = colText(stmt, 2);
        bool comparison = false;
        if (leaf.hasValue) {
            const bool equal = severity == leaf.value.toString();
            comparison = leaf.op == QStringLiteral("eq") ? equal : !equal;
        } else {
            comparison = leaf.op == QStringLiteral("eq");
        }
        if (!comparison) continue;
        const QDateTime eventTime = QDateTime::fromString(effectiveTime, Qt::ISODateWithMs).toUTC();
        if (!eventTime.isValid()) continue;
        if (!result.evidenceTime.isValid() || eventTime > result.evidenceTime) {
            result.evidenceTime = eventTime;
            result.lastEvidenceAt = effectiveTime;
        }
        result.allowed = true;
        appendUnique(result.sourceIds, sourceId);
        appendUnique(result.eventIds, eventId);
    }
    sqlite3_finalize(stmt);
    return result;
}



inline LeafEvalResult evaluateLeaf(sqlite3* db, const RiskRuleSpec& rule, const RiskLeafSpec& leaf,
                            const QDateTime& evalTime, const QJsonObject& prevLeafStates,
                            QJsonObject& leafStates, ProjectError& e) {
    Q_UNUSED(e);
    QStringList sources;
    if (!leaf.sourceId.isEmpty()) {
        sqlite3_stmt* stmt = nullptr;
        if (prep(db, "SELECT 1 FROM source WHERE id=? AND site_id=? AND area_id=?", &stmt)) {
            sqlite3_bind_text(stmt, 1, leaf.sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, rule.siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, rule.areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) sources.append(leaf.sourceId);
            sqlite3_finalize(stmt);
        }
    } else if (leaf.isEvent) {
        sources = eventSourceList(db, rule.siteId, rule.areaId, leaf.eventType);
    } else {
        sources = latestSourceList(db, rule.siteId, rule.areaId, leaf.pointCode);
    }

    bool anySatisfied = false;
    QStringList sourceIds;
    QStringList sampleIds;
    QStringList eventIds;
    QDateTime latestEvidence;

    for (const QString& sourceId : sources) {
        LeafEvalResult raw = leaf.isEvent
            ? evaluateEventLeafForSource(db, leaf, rule.siteId, rule.areaId, sourceId, evalTime)
            : evaluateTelemetryLeafForSource(db, leaf, sourceId, evalTime);
        if (!raw.allowed) continue;
        anySatisfied = true;
        appendUniqueSorted(sourceIds, raw.sourceIds);
        appendUniqueSorted(sampleIds, raw.sampleIds);
        appendUniqueSorted(eventIds, raw.eventIds);
        if (raw.evidenceTime.isValid() && (!latestEvidence.isValid() || raw.evidenceTime > latestEvidence)) {
            latestEvidence = raw.evidenceTime;
        }
    }

    LeafEvalResult combined;
    combined.allowed = anySatisfied;
    if (anySatisfied) {
        const QJsonObject previous = prevLeafStates.value(leaf.path).toObject();
        QDateTime first = evalTime;
        QDateTime previousFirst;
        if (previous.value(QStringLiteral("satisfied")).toBool()
            && parseUtcTimestamp(previous.value(QStringLiteral("firstSatisfiedAt")).toString(), previousFirst)
            && previousFirst <= evalTime) {
            first = previousFirst;
        }
        combined.firstSatisfiedAt = isoString(first);
        combined.sustained = first.secsTo(evalTime) >= leaf.sustainSeconds;
        combined.evidenceTime = latestEvidence;
        combined.lastEvidenceAt = latestEvidence.isValid()
            ? isoString(latestEvidence) : isoString(evalTime);
        combined.sourceIds = sourceIds;
        combined.sampleIds = sampleIds;
        combined.eventIds = eventIds;
    }

    QJsonObject state{
        {QStringLiteral("satisfied"), combined.allowed},
        {QStringLiteral("sustained"), combined.sustained},
        {QStringLiteral("firstSatisfiedAt"), combined.firstSatisfiedAt.isEmpty()
             ? QJsonValue(QJsonValue::Null) : QJsonValue(combined.firstSatisfiedAt)},
        {QStringLiteral("lastEvidenceAt"), combined.lastEvidenceAt.isEmpty()
             ? QJsonValue(QJsonValue::Null) : QJsonValue(combined.lastEvidenceAt)},
        {QStringLiteral("sourceIds"), stringArray(combined.sourceIds)},
        {QStringLiteral("sampleIds"), stringArray(combined.sampleIds)},
        {QStringLiteral("eventIds"), stringArray(combined.eventIds)}
    };
    leafStates.insert(leaf.path, state);
    return combined;
}

inline void mergeNodeEvidence(NodeEvalResult& target, const NodeEvalResult& source) {
    appendUniqueSorted(target.sourceIds, source.sourceIds);
    appendUniqueSorted(target.sampleIds, source.sampleIds);
    appendUniqueSorted(target.eventIds, source.eventIds);
}

inline NodeEvalResult evaluateNode(sqlite3* db, const RiskRuleSpec& rule, const RiskNodeSpec& node,
                            const QDateTime& evalTime, const QJsonObject& prevLeafStates,
                            QJsonObject& leafStates, ProjectError& e) {
    NodeEvalResult out;
    if (node.kind == RuleNodeKind::Leaf) {
        const LeafEvalResult leaf = evaluateLeaf(db, rule, node.leaf, evalTime, prevLeafStates,
                                                 leafStates, e);
        out.satisfied = leaf.allowed;
        out.active = leaf.sustained;
        if (out.satisfied) {
            out.firstSatisfiedAt = leaf.firstSatisfiedAt;
            appendUniqueSorted(out.sourceIds, leaf.sourceIds);
            appendUniqueSorted(out.sampleIds, leaf.sampleIds);
            appendUniqueSorted(out.eventIds, leaf.eventIds);
        }
        return out;
    }
    if (node.kind == RuleNodeKind::CrossSource) {
        QVector<LeafEvalResult> leaves;
        for (const RiskLeafSpec& leaf : node.crossLeaves) {
            leaves.append(evaluateLeaf(db, rule, leaf, evalTime, prevLeafStates, leafStates, e));
        }
        if (leaves.size() == 2) {
            const bool bothSatisfied = leaves.at(0).allowed && leaves.at(1).allowed;
            const bool inWindow = leaves.at(0).evidenceTime.isValid() && leaves.at(1).evidenceTime.isValid()
                && std::llabs(leaves.at(0).evidenceTime.secsTo(leaves.at(1).evidenceTime)) <= node.windowSeconds;
            out.satisfied = bothSatisfied && inWindow;
            out.active = out.satisfied && leaves.at(0).sustained && leaves.at(1).sustained;
            if (out.satisfied) {
                QDateTime left;
                QDateTime right;
                parseUtcTimestamp(leaves.at(0).firstSatisfiedAt, left);
                parseUtcTimestamp(leaves.at(1).firstSatisfiedAt, right);
                if (left.isValid() && right.isValid()) out.firstSatisfiedAt = isoString(std::max(left, right));
                else out.firstSatisfiedAt = isoString(evalTime);
            }
        }
        if (out.satisfied) {
            for (const LeafEvalResult& leaf : leaves) {
                appendUniqueSorted(out.sourceIds, leaf.sourceIds);
                appendUniqueSorted(out.sampleIds, leaf.sampleIds);
                appendUniqueSorted(out.eventIds, leaf.eventIds);
            }
        }
        return out;
    }

    bool allSatisfied = !node.children.isEmpty();
    bool anySatisfied = false;
    bool allActive = !node.children.isEmpty();
    bool anyActive = false;
    QVector<QDateTime> satisfiedStarts;
    for (const RiskNodeSpec& child : node.children) {
        const NodeEvalResult childResult = evaluateNode(db, rule, child, evalTime, prevLeafStates,
                                                       leafStates, e);
        QDateTime childStarted;
        const bool hasChildStarted = parseUtcTimestamp(childResult.firstSatisfiedAt, childStarted);
        if (childResult.satisfied) {
            anySatisfied = true;
            if (hasChildStarted) satisfiedStarts.append(childStarted);
        } else {
            allSatisfied = false;
        }
        if (childResult.active) {
            anyActive = true;
            mergeNodeEvidence(out, childResult);
        } else {
            allActive = false;
        }
    }
    if (node.kind == RuleNodeKind::All) {
        out.satisfied = allSatisfied;
        if (out.satisfied && satisfiedStarts.size() == node.children.size()) {
            out.firstSatisfiedAt = isoString(*std::max_element(satisfiedStarts.cbegin(), satisfiedStarts.cend()));
        }
        out.active = out.satisfied && allActive;
    } else {
        out.satisfied = anySatisfied;
        if (out.satisfied && !satisfiedStarts.isEmpty()) {
            out.firstSatisfiedAt = isoString(*std::min_element(satisfiedStarts.cbegin(), satisfiedStarts.cend()));
        }
        out.active = out.satisfied && anyActive;
    }
    return out;
}

inline QJsonArray leafSummaryArray(const QJsonObject& leafStates) {
    QJsonArray summaries;
    for (auto it = leafStates.begin(); it != leafStates.end(); ++it) {
        const QJsonObject state = it.value().toObject();
        summaries.append(QJsonObject{
            {QStringLiteral("path"), it.key()},
            {QStringLiteral("satisfied"), state.value(QStringLiteral("satisfied")).toBool()},
            {QStringLiteral("sustained"), state.value(QStringLiteral("sustained")).toBool()},
            {QStringLiteral("firstSatisfiedAt"), state.value(QStringLiteral("firstSatisfiedAt"))},
            {QStringLiteral("lastEvidenceAt"), state.value(QStringLiteral("lastEvidenceAt"))},
            {QStringLiteral("sourceIds"), state.value(QStringLiteral("sourceIds")).toArray()},
            {QStringLiteral("sampleCount"), state.value(QStringLiteral("sampleIds")).toArray().size()},
            {QStringLiteral("eventCount"), state.value(QStringLiteral("eventIds")).toArray().size()}
        });
    }
    return summaries;
}

inline QJsonObject safeTriggerContext(const RiskRuleSpec& spec, const QString& conditionStartedAt,
                               const QString& triggerTime, const QJsonObject& leafStates) {
    return QJsonObject{
        {QStringLiteral("ruleId"), spec.ruleId},
        {QStringLiteral("version"), spec.version},
        {QStringLiteral("siteId"), spec.siteId},
        {QStringLiteral("areaId"), spec.areaId},
        {QStringLiteral("incidentType"), spec.incidentType},
        {QStringLiteral("severity"), spec.severity},
        {QStringLiteral("conditionStartedAt"), conditionStartedAt.isEmpty()
             ? QJsonValue(QJsonValue::Null) : QJsonValue(conditionStartedAt)},
        {QStringLiteral("triggerTime"), triggerTime},
        {QStringLiteral("windowSeconds"), static_cast<double>(spec.windowSeconds)},
        {QStringLiteral("leafSummary"), leafSummaryArray(leafStates)}
    };
}

inline QJsonObject triggerRowJson(sqlite3_stmt* stmt) {
    const auto jsonColumn = [&](int col) -> QJsonValue {
        const QString text = colText(stmt, col);
        if (text.isEmpty()) return QJsonValue(QJsonValue::Null);
        const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
        if (document.isArray()) return document.array();
        if (document.isObject()) return document.object();
        return QJsonValue(QJsonValue::Null);
    };
    return QJsonObject{
        {QStringLiteral("id"), colText(stmt, 0)},
        {QStringLiteral("ruleId"), colText(stmt, 1)},
        {QStringLiteral("ruleVersion"), static_cast<double>(colInt(stmt, 2))},
        {QStringLiteral("siteId"), colText(stmt, 3)},
        {QStringLiteral("areaId"), colText(stmt, 4)},
        {QStringLiteral("incidentType"), colText(stmt, 5)},
        {QStringLiteral("severity"), colText(stmt, 6)},
        {QStringLiteral("dedupKey"), colText(stmt, 7)},
        {QStringLiteral("contextHash"), colText(stmt, 8)},
        {QStringLiteral("triggerTime"), colText(stmt, 9)},
        {QStringLiteral("sourceIds"), jsonColumn(10)},
        {QStringLiteral("sampleIds"), jsonColumn(11)},
        {QStringLiteral("eventIds"), jsonColumn(12)},
        {QStringLiteral("context"), jsonColumn(13)},
        {QStringLiteral("incidentId"), sqlite3_column_type(stmt, 14) == SQLITE_NULL
             ? QJsonValue(QJsonValue::Null) : QJsonValue(colText(stmt, 14))},
        {QStringLiteral("associationStatus"), colText(stmt, 15)},
        {QStringLiteral("createdAt"), colText(stmt, 16)}
    };
}

inline constexpr const char* kTriggerColumns =
    "id,rule_id,rule_version,site_id,area_id,incident_type,severity,dedup_key,context_hash,"
    "trigger_time,source_ids_json,sample_ids_json,event_ids_json,context_json,incident_id,"
    "association_status,created_at";

} // namespace factoryguard::data_internal::risk

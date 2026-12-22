#include "data_store.h"
#include "crypto.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace {

constexpr int kMaxRuleLeaves = 64;
constexpr int kMaxRuleDepth = 4;
constexpr qint64 kMaxRuleWindowSeconds = 86400;
constexpr int kMaxRuleEvidenceIds = 64;

void riskErr(ProjectError& e, const QString& code, const QString& message, bool retryable = false) {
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

bool safePointCode(const QString& value) {
    static const QRegularExpression pattern(QStringLiteral("^[a-z0-9](?:[a-z0-9_]{0,62}[a-z0-9])?$"));
    return value.size() >= 2 && value.size() <= 64 && pattern.match(value).hasMatch();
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

bool parseUtcTimestamp(const QString& text, QDateTime& out) {
    if (!(text.endsWith('Z') || text.endsWith(QStringLiteral("+00:00")))) return false;
    const QDateTime parsed = QDateTime::fromString(text, Qt::ISODateWithMs);
    if (!parsed.isValid()) return false;
    out = parsed.toUTC();
    return true;
}

QString isoString(const QDateTime& value) {
    return value.toUTC().toString(Qt::ISODateWithMs);
}

QString canonicalJson(const QJsonObject& object) {
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

bool integerParam(const QJsonObject& p, const QString& key, qint64 defaultValue,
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

bool rejectUnknownParams(const QJsonObject& p, const QSet<QString>& allowed, ProjectError& e) {
    for (auto it = p.begin(); it != p.end(); ++it) {
        if (!allowed.contains(it.key())) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("request contains an unsupported field"));
            return false;
        }
    }
    return true;
}

bool isSeverity(const QString& value) {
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

bool loadRulePointInfos(sqlite3* db, const QString& siteId, const QString& areaId,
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

bool manifestDeclaresEvent(const QJsonObject& manifest, const QString& eventType) {
    for (const QJsonValue& value : manifest.value(QStringLiteral("eventMappings")).toArray()) {
        if (value.isObject() && value.toObject().value(QStringLiteral("eventType")).toString() == eventType)
            return true;
    }
    return false;
}

bool loadRuleEventSources(sqlite3* db, const QString& siteId, const QString& areaId,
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

bool validateRuleScope(sqlite3* db, const QString& siteId, const QString& areaId, ProjectError& e) {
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

bool parseLeafSpec(sqlite3* db, const QJsonObject& raw, const QString& path,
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

bool parseCrossNode(sqlite3* db, const QJsonObject& raw, const QString& path,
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

bool parseConditionArray(sqlite3* db, const QJsonArray& array, const QString& prefix,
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

void collectRuleStats(const RiskNodeSpec& node, int& leaves, qint64& maxSustain) {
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

bool parseRiskRule(sqlite3* db, const QJsonObject& input, RiskRuleSpec& spec, ProjectError& e) {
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

bool loadRuleSummary(sqlite3* db, const QString& ruleId, RuleSummary& out) {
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

QJsonObject ruleSummaryJson(const RuleSummary& rule) {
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

bool loadRuleState(sqlite3* db, const QString& ruleId, RuleState& out) {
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

qint64 stateMaxAgeSeconds(const RiskRuleSpec& spec) {
    bool ok = false;
    const qint64 configured = qEnvironmentVariable("FG_RISK_STATE_MAX_AGE_SECONDS").trimmed().toLongLong(&ok);
    if (ok && configured > 0) return configured;
    return std::max<qint64>(60, spec.windowSeconds * 2 + spec.maxSustainSeconds);
}

QJsonObject ruleStateJson(const RuleSummary& rule, const RuleState& state, const RiskRuleSpec& spec) {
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

bool areaBelongsToSite(sqlite3* db, const QString& areaId, const QString& siteId) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, "SELECT 1 FROM area WHERE id=? AND site_id=? AND status='ACTIVE'", &stmt)) return false;
    sqlite3_bind_text(stmt, 1, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return ok;
}

bool qualityAllowed(const QString& policy, const QString& quality) {
    if (policy == QStringLiteral("ANY")) return true;
    if (policy == QStringLiteral("GOOD_AND_UNCERTAIN"))
        return quality == QStringLiteral("GOOD") || quality == QStringLiteral("UNCERTAIN");
    return quality == QStringLiteral("GOOD");
}

bool compareNumeric(double lhs, const QString& op, double rhs) {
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

void appendUnique(QStringList& target, const QString& value) {
    if (value.isEmpty() || target.contains(value) || target.size() >= kMaxRuleEvidenceIds) return;
    target.append(value);
}

void appendUniqueSorted(QStringList& target, const QStringList& values) {
    QSet<QString> set;
    for (const QString& value : target) set.insert(value);
    for (const QString& value : values) set.insert(value);
    target = QStringList(set.cbegin(), set.cend());
    std::sort(target.begin(), target.end());
    if (target.size() > kMaxRuleEvidenceIds) target = target.mid(0, kMaxRuleEvidenceIds);
}

QJsonArray stringArray(const QStringList& values) {
    QJsonArray out;
    for (const QString& value : values) out.append(value);
    return out;
}

QStringList latestSourceList(sqlite3* db, const QString& siteId, const QString& areaId, const QString& pointCode) {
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

QStringList eventSourceList(sqlite3* db, const QString& siteId, const QString& areaId, const QString& eventType) {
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

bool parseNumericSample(sqlite3_stmt* stmt, int column, double& out) {
    if (sqlite3_column_type(stmt, column) == SQLITE_NULL) return false;
    out = sqlite3_column_double(stmt, column);
    return std::isfinite(out);
}

LeafEvalResult evaluateTelemetryLeafForSource(sqlite3* db, const RiskLeafSpec& leaf,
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

LeafEvalResult evaluateEventLeafForSource(sqlite3* db, const RiskLeafSpec& leaf,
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

} // namespace

namespace {

LeafEvalResult evaluateLeaf(sqlite3* db, const RiskRuleSpec& rule, const RiskLeafSpec& leaf,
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

void mergeNodeEvidence(NodeEvalResult& target, const NodeEvalResult& source) {
    appendUniqueSorted(target.sourceIds, source.sourceIds);
    appendUniqueSorted(target.sampleIds, source.sampleIds);
    appendUniqueSorted(target.eventIds, source.eventIds);
}

NodeEvalResult evaluateNode(sqlite3* db, const RiskRuleSpec& rule, const RiskNodeSpec& node,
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

QJsonArray leafSummaryArray(const QJsonObject& leafStates) {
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

QJsonObject safeTriggerContext(const RiskRuleSpec& spec, const QString& conditionStartedAt,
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

QJsonObject triggerRowJson(sqlite3_stmt* stmt) {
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

const char* kTriggerColumns =
    "id,rule_id,rule_version,site_id,area_id,incident_type,severity,dedup_key,context_hash,"
    "trigger_time,source_ids_json,sample_ids_json,event_ids_json,context_json,incident_id,"
    "association_status,created_at";

} // namespace

bool DataStore::evaluateOneRiskRule(const QString& ruleId, int ruleVersion,
                                    const QJsonObject& definition, const QString& evalTime,
                                    QJsonObject& evaluation, ProjectError& e) {
    RiskRuleSpec spec;
    if (!parseRiskRule(db_, definition, spec, e)) return false;
    if (spec.ruleId != ruleId || spec.version != ruleVersion) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("rule identity does not match persisted version"));
        return false;
    }
    QDateTime evalDateTime;
    if (!parseUtcTimestamp(evalTime, evalDateTime)) {
        riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("evalTime must be UTC ISO 8601"));
        return false;
    }
    QElapsedTimer evaluationTimer;
    evaluationTimer.start();

    RuleState StateBefore;
    loadRuleState(db_, ruleId, StateBefore);
    QJsonObject previousLeafStates = QJsonDocument::fromJson(StateBefore.leafStateJson.toUtf8()).object();
    if (!StateBefore.exists || StateBefore.version != ruleVersion) {
        previousLeafStates = {};
    }
    QDateTime previousEvaluated;
    if (StateBefore.exists && StateBefore.version == ruleVersion
        && (!parseUtcTimestamp(StateBefore.lastEvaluatedAt, previousEvaluated)
            || std::llabs(previousEvaluated.secsTo(evalDateTime)) > stateMaxAgeSeconds(spec)
            || evalDateTime < previousEvaluated)) {
        // Stale, invalid, or out-of-order state must never preserve a timer.
        previousLeafStates = {};
    }

    QJsonObject leafStates;
    NodeEvalResult nodeResult = evaluateNode(db_, spec, spec.root, evalDateTime,
                                             previousLeafStates, leafStates, e);
    if (e.isError()) return false;

    const bool active = nodeResult.active;
    const QString conditionStartedAt = nodeResult.satisfied
        ? (nodeResult.firstSatisfiedAt.isEmpty() ? isoString(evalDateTime) : nodeResult.firstSatisfiedAt)
        : QString();

    const QJsonArray leafSummary = leafSummaryArray(leafStates);
    QJsonObject contextObject{
        {QStringLiteral("ruleId"), spec.ruleId},
        {QStringLiteral("version"), spec.version},
        {QStringLiteral("siteId"), spec.siteId},
        {QStringLiteral("areaId"), spec.areaId},
        {QStringLiteral("windowSeconds"), static_cast<double>(spec.windowSeconds)},
        {QStringLiteral("active"), active},
        {QStringLiteral("conditionStartedAt"), conditionStartedAt.isEmpty()
             ? QJsonValue(QJsonValue::Null) : QJsonValue(conditionStartedAt)},
        {QStringLiteral("leafSummary"), leafSummary}
    };
    const QString contextHash = active ? fgSha256Hex(canonicalJson(contextObject).toUtf8()) : QString();

    bool triggerCreated = false;
    bool deduped = false;
    QString dedupKey;
    QJsonObject triggerJson;
    QString triggerId;
    if (active) {
        QDateTime started;
        if (!parseUtcTimestamp(conditionStartedAt, started)) started = evalDateTime;
        if (spec.dedupWindowSeconds > 0) {
            dedupKey = QStringLiteral("%1:%2:%3")
                           .arg(spec.ruleId, spec.areaId)
                           .arg(evalDateTime.toSecsSinceEpoch() / spec.dedupWindowSeconds);
        } else {
            dedupKey = QStringLiteral("%1:%2:start:%3")
                           .arg(spec.ruleId, spec.areaId)
                           .arg(started.toSecsSinceEpoch());
        }
        QStringList sourceIds = nodeResult.sourceIds;
        QStringList sampleIds = nodeResult.sampleIds;
        QStringList eventIds = nodeResult.eventIds;
        const QString triggerTime = isoString(evalDateTime);
        const QString createdAt = now();
        triggerId = newId();
        const QJsonObject triggerContext = safeTriggerContext(spec, conditionStartedAt, triggerTime, leafStates);
        const QByteArray sourceJson = QJsonDocument(stringArray(sourceIds)).toJson(QJsonDocument::Compact);
        const QByteArray sampleJson = QJsonDocument(stringArray(sampleIds)).toJson(QJsonDocument::Compact);
        const QByteArray eventJson = QJsonDocument(stringArray(eventIds)).toJson(QJsonDocument::Compact);
        const QByteArray contextJson = QJsonDocument(triggerContext).toJson(QJsonDocument::Compact);

        sqlite3_stmt* stmt = nullptr;
        if (!prep(db_,
                  "INSERT OR IGNORE INTO risk_trigger(id,rule_id,rule_version,site_id,area_id,incident_type,"
                  "severity,dedup_key,context_hash,trigger_time,source_ids_json,sample_ids_json,"
                  "event_ids_json,context_json,incident_id,association_status,created_at) "
                  "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,NULL,'PENDING_PHASE3',?)",
                  &stmt)) {
            riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk trigger storage is unavailable"), true);
            return false;
        }
        sqlite3_bind_text(stmt, 1, triggerId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, spec.ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 3, spec.version);
        sqlite3_bind_text(stmt, 4, spec.siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, spec.areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 6, spec.incidentType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 7, spec.severity.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 8, dedupKey.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 9, contextHash.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 10, triggerTime.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 11, sourceJson.constData(), sourceJson.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 12, sampleJson.constData(), sampleJson.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 13, eventJson.constData(), eventJson.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 14, contextJson.constData(), contextJson.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 15, createdAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk trigger storage failed"), true);
            return false;
        }
        triggerCreated = sqlite3_changes(db_) == 1;
        deduped = !triggerCreated;

        const QString lookupSql = QStringLiteral("SELECT %1 FROM risk_trigger WHERE rule_id=? AND dedup_key=?")
                                      .arg(QString::fromLatin1(kTriggerColumns));
        sqlite3_stmt* lookup = nullptr;
        if (!prep(db_, lookupSql, &lookup)) {
            riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk trigger lookup failed"), true);
            return false;
        }
        sqlite3_bind_text(lookup, 1, spec.ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(lookup, 2, dedupKey.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(lookup) == SQLITE_ROW) {
            triggerJson = triggerRowJson(lookup);
            triggerId = triggerJson.value(QStringLiteral("id")).toString();
            triggerJson.insert(QStringLiteral("deduped"), deduped);
        } else {
            sqlite3_finalize(lookup);
            riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk trigger could not be read"), true);
            return false;
        }
        sqlite3_finalize(lookup);

        const QJsonObject auditDetail{
            {QStringLiteral("ruleId"), spec.ruleId},
            {QStringLiteral("version"), spec.version},
            {QStringLiteral("siteId"), spec.siteId},
            {QStringLiteral("areaId"), spec.areaId},
            {QStringLiteral("dedupKey"), dedupKey},
            {QStringLiteral("contextHash"), contextHash},
            {QStringLiteral("result"), triggerCreated ? QStringLiteral("CREATE") : QStringLiteral("DEDUP")},
            {QStringLiteral("incidentId"), QJsonValue(QJsonValue::Null)},
            {QStringLiteral("errorCode"), QString()}
        };
        audit(QStringLiteral("system:rule-engine"),
              triggerCreated ? QStringLiteral("RISK_TRIGGER_CREATE") : QStringLiteral("RISK_TRIGGER_DEDUP"),
              QStringLiteral("RISK_TRIGGER"), triggerId, QStringLiteral("SUCCESS"),
              canonicalJson(auditDetail));
    }

    const QString leafStateJson = canonicalJson(leafStates);
    const QString updatedAt = now();
    const QString lastTriggeredAt = triggerCreated ? isoString(evalDateTime) : StateBefore.lastTriggeredAt;
    const qint64 triggerSequence = StateBefore.triggerSequence + (triggerCreated ? 1 : 0);
    const double elapsedMs = static_cast<double>(evaluationTimer.nsecsElapsed()) / 1000000.0;
    const qint64 evaluationCount = StateBefore.evaluationCount + 1;
    const qint64 dedupCount = StateBefore.dedupCount + (deduped ? 1 : 0);
    const double averageEvaluationLatencyMs = evaluationCount > 1
        ? (StateBefore.averageEvaluationLatencyMs * static_cast<double>(evaluationCount - 1) + elapsedMs)
            / static_cast<double>(evaluationCount)
        : elapsedMs;

    sqlite3_stmt* stateStmt = nullptr;
    if (!prep(db_,
              "UPDATE risk_rule_state SET site_id=?,area_id=?,version=?,condition_started_at=?,"
              "last_evaluated_at=?,last_triggered_at=?,active=?,context_hash=?,leaf_state_json=?,"
              "trigger_sequence=?,evaluation_count=?,dedup_count=?,average_evaluation_latency_ms=?,"
              "last_error_code=NULL,updated_at=? WHERE rule_id=?",
              &stateStmt)) {
        riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk state storage is unavailable"), true);
        return false;
    }
    auto bindNullableText = [&](int col, const QString& value) {
        if (value.isEmpty()) sqlite3_bind_null(stateStmt, col);
        else sqlite3_bind_text(stateStmt, col, value.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    };
    sqlite3_bind_text(stateStmt, 1, spec.siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stateStmt, 2, spec.areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stateStmt, 3, spec.version);
    bindNullableText(4, conditionStartedAt);
    bindNullableText(5, isoString(evalDateTime));
    bindNullableText(6, lastTriggeredAt);
    sqlite3_bind_int(stateStmt, 7, active ? 1 : 0);
    sqlite3_bind_text(stateStmt, 8, contextHash.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stateStmt, 9, leafStateJson.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stateStmt, 10, triggerSequence);
    sqlite3_bind_int64(stateStmt, 11, evaluationCount);
    sqlite3_bind_int64(stateStmt, 12, dedupCount);
    sqlite3_bind_double(stateStmt, 13, averageEvaluationLatencyMs);
    sqlite3_bind_text(stateStmt, 14, updatedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stateStmt, 15, spec.ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    int stateRc = sqlite3_step(stateStmt);
    const int changed = stateRc == SQLITE_DONE ? sqlite3_changes(db_) : 0;
    sqlite3_finalize(stateStmt);
    if (stateRc != SQLITE_DONE) {
        riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk state storage failed"), true);
        return false;
    }
    if (changed == 0) {
        if (!prep(db_,
                  "INSERT INTO risk_rule_state(rule_id,site_id,area_id,version,condition_started_at,"
                  "last_evaluated_at,last_triggered_at,active,context_hash,leaf_state_json,trigger_sequence,"
                  "evaluation_count,dedup_count,average_evaluation_latency_ms,last_error_code,"
                  "recovery_failures,updated_at) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,NULL,0,?)",
                  &stateStmt)) {
            riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk state storage is unavailable"), true);
            return false;
        }
        sqlite3_bind_text(stateStmt, 1, spec.ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stateStmt, 2, spec.siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stateStmt, 3, spec.areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stateStmt, 4, spec.version);
        bindNullableText(5, conditionStartedAt);
        bindNullableText(6, isoString(evalDateTime));
        bindNullableText(7, lastTriggeredAt);
        sqlite3_bind_int(stateStmt, 8, active ? 1 : 0);
        sqlite3_bind_text(stateStmt, 9, contextHash.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stateStmt, 10, leafStateJson.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stateStmt, 11, triggerSequence);
        sqlite3_bind_int64(stateStmt, 12, evaluationCount);
        sqlite3_bind_int64(stateStmt, 13, dedupCount);
        sqlite3_bind_double(stateStmt, 14, averageEvaluationLatencyMs);
        sqlite3_bind_text(stateStmt, 15, updatedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        stateRc = sqlite3_step(stateStmt);
        sqlite3_finalize(stateStmt);
        if (stateRc != SQLITE_DONE) {
            riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk state storage failed"), true);
            return false;
        }
    }

    if (triggerCreated) {
        emitSituationEvent(spec.siteId, QStringLiteral("RISK_TRIGGER_CREATED"), triggerId,
                           spec.severity, spec.incidentType,
                           QJsonObject{{QStringLiteral("ruleId"), spec.ruleId},
                                       {QStringLiteral("areaId"), spec.areaId},
                                       {QStringLiteral("triggerTime"), isoString(evalDateTime)},
                                       {QStringLiteral("sourceIds"), triggerJson.value(QStringLiteral("sourceIds"))}});
    } else if (StateBefore.active && !active) {
        emitSituationEvent(spec.siteId, QStringLiteral("RISK_TRIGGER_CLEARED"), spec.ruleId,
                           QStringLiteral("low"), QStringLiteral("rule-condition-cleared"),
                           QJsonObject{{QStringLiteral("ruleId"), spec.ruleId},
                                       {QStringLiteral("areaId"), spec.areaId}});
    }
    evaluation = QJsonObject{
        {QStringLiteral("ruleId"), spec.ruleId},
        {QStringLiteral("ruleVersion"), spec.version},
        {QStringLiteral("siteId"), spec.siteId},
        {QStringLiteral("areaId"), spec.areaId},
        {QStringLiteral("evalTime"), isoString(evalDateTime)},
        {QStringLiteral("active"), active},
        {QStringLiteral("conditionStartedAt"), conditionStartedAt.isEmpty()
             ? QJsonValue(QJsonValue::Null) : QJsonValue(conditionStartedAt)},
        {QStringLiteral("contextHash"), contextHash},
        {QStringLiteral("dedupKey"), dedupKey.isEmpty()
             ? QJsonValue(QJsonValue::Null) : QJsonValue(dedupKey)},
        {QStringLiteral("triggerCreated"), triggerCreated},
        {QStringLiteral("deduped"), deduped},
        {QStringLiteral("evaluationCount"), static_cast<double>(evaluationCount)},
        {QStringLiteral("dedupCount"), static_cast<double>(dedupCount)},
        {QStringLiteral("averageEvaluationLatencyMs"), averageEvaluationLatencyMs},
        {QStringLiteral("trigger"), triggerJson.isEmpty()
             ? QJsonValue(QJsonValue::Null) : QJsonValue(triggerJson)}
    };
    return true;
}

bool DataStore::evaluateRiskRulesForMessage(const QString& siteId, const QString& areaId,
                                            const QString& evalTime, ProjectError& e) {
    QDateTime evalDateTime;
    if (!parseUtcTimestamp(evalTime, evalDateTime)) {
        riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("evaluation time is invalid"));
        return false;
    }
    struct RuleRow {
        QString ruleId;
        int version = 0;
        QJsonObject definition;
    };
    QVector<RuleRow> rules;
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db_,
              "SELECT r.rule_id,r.current_version,v.definition_json FROM risk_rule r "
              "JOIN risk_rule_version v ON v.rule_id=r.rule_id AND v.version=r.current_version "
              "WHERE r.site_id=? AND r.area_id=? AND r.enabled=1 ORDER BY r.rule_id LIMIT 101",
              &stmt)) {
        riskErr(e, QStringLiteral("INTERNAL"), QStringLiteral("risk rule query failed"));
        return false;
    }
    sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (rules.size() >= 100) {
            sqlite3_finalize(stmt);
            riskErr(e, QStringLiteral("INTERNAL"), QStringLiteral("too many enabled rules in Area"));
            return false;
        }
        RuleRow row;
        row.ruleId = colText(stmt, 0);
        row.version = static_cast<int>(colInt(stmt, 1));
        row.definition = QJsonDocument::fromJson(colText(stmt, 2).toUtf8()).object();
        rules.append(row);
    }
    sqlite3_finalize(stmt);
    if (rules.isEmpty()) return true;

    if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
        riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk evaluation transaction failed"), true);
        return false;
    }
    for (const RuleRow& rule : rules) {
        QJsonObject evaluation;
        if (!evaluateOneRiskRule(rule.ruleId, rule.version, rule.definition, evalTime, evaluation, e)) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            return false;
        }
    }
    if (!exec(db_, "COMMIT;", nullptr)) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk evaluation commit failed"), true);
        return false;
    }
    return true;
}

bool DataStore::recoverRiskStates(QString* error) {
    if (!db_) {
        if (error) *error = QStringLiteral("risk state recovery requires an open database");
        return false;
    }
    if (!exec(db_, "BEGIN IMMEDIATE;", error)) return false;
    const QString ts = now();
    sqlite3_stmt* stmt = nullptr;
    bool ok = prepare(db_,
        "INSERT OR IGNORE INTO risk_rule_state(rule_id,site_id,area_id,version,active,"
        "leaf_state_json,trigger_sequence,recovery_failures,updated_at) "
        "SELECT rule_id,site_id,area_id,current_version,0,'{}',0,0,? FROM risk_rule", &stmt, nullptr);
    if (ok) {
        sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
    }
    QVector<QPair<QString, QString>> resets;
    if (ok) {
        stmt = nullptr;
        ok = prepare(db_,
            "SELECT s.rule_id,s.version,s.active,s.condition_started_at,s.leaf_state_json,"
            "r.current_version,r.enabled FROM risk_rule_state s JOIN risk_rule r ON r.rule_id=s.rule_id",
            &stmt, nullptr);
    }
    if (ok) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QString ruleId = colText(stmt, 0);
            const int stateVersion = static_cast<int>(colInt(stmt, 1));
            const bool active = sqlite3_column_int(stmt, 2) == 1;
            const bool hasConditionStart = sqlite3_column_type(stmt, 3) != SQLITE_NULL;
            const QString leafState = colText(stmt, 4).trimmed();
            const int currentVersion = static_cast<int>(colInt(stmt, 5));
            const bool enabled = sqlite3_column_int(stmt, 6) == 1;
            QString code;
            if (!enabled) code = QStringLiteral("RULE_DISABLED");
            else if (stateVersion != currentVersion) code = QStringLiteral("VERSION_CHANGED");
            else if (active) code = QStringLiteral("RESTART_RESET");
            else if (hasConditionStart) code = QStringLiteral("CONDITION_STATE_RESET");
            else if (!leafState.isEmpty() && leafState != QStringLiteral("{}")) code = QStringLiteral("TIMER_STATE_RESET");
            if (!code.isEmpty()) resets.append({ruleId, code});
        }
        sqlite3_finalize(stmt);
    }
    if (ok) {
        for (const auto& reset : resets) {
            stmt = nullptr;
            ok = prepare(db_,
                "UPDATE risk_rule_state SET active=0,condition_started_at=NULL,leaf_state_json='{}',"
                "context_hash='',last_error_code=?,recovery_failures=recovery_failures+1,updated_at=? "
                "WHERE rule_id=?", &stmt, nullptr);
            if (!ok) break;
            sqlite3_bind_text(stmt, 1, reset.second.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, reset.first.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
            if (!ok) break;
        }
    }
    if (!ok || !exec(db_, "COMMIT;", nullptr)) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        if (error) *error = QStringLiteral("risk state recovery failed");
        return false;
    }
    if (!resets.isEmpty()) {
        const QJsonObject detail{{QStringLiteral("resetRules"), static_cast<double>(resets.size())}};
        audit(QStringLiteral("system:rule-engine"), QStringLiteral("RISK_STATE_RECOVER"),
              QStringLiteral("RISK_RULE_STATE"), QStringLiteral("all"), QStringLiteral("SUCCESS"),
              canonicalJson(detail));
    }
    return true;
}

QJsonObject DataStore::methodRisk(const QString& method, const QJsonObject& p, ProjectError& e) {
    if (method == QStringLiteral("risk.rule.create")) {
        static const QSet<QString> allowed{
            QStringLiteral("requesterUserId"), QStringLiteral("ruleId"), QStringLiteral("version"),
            QStringLiteral("siteId"), QStringLiteral("areaId"), QStringLiteral("enabled"),
            QStringLiteral("windowSeconds"), QStringLiteral("incidentType"), QStringLiteral("severity"),
            QStringLiteral("dedupWindowSeconds"), QStringLiteral("all"), QStringLiteral("any"),
            QStringLiteral("operator"), QStringLiteral("conditions"), QStringLiteral("cross_source_window")
        };
        if (!rejectUnknownParams(p, allowed, e)) return {};
        const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
        if (requester.isEmpty()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId is required"));
            return {};
        }
        QJsonObject candidate = p;
        candidate.remove(QStringLiteral("requesterUserId"));
        QString ruleId = candidate.value(QStringLiteral("ruleId")).toString();
        if (ruleId.isEmpty()) {
            ruleId = QStringLiteral("rule-") + QUuid::createUuid().toString(QUuid::Id128).left(16);
            candidate.insert(QStringLiteral("ruleId"), ruleId);
        }
        const QString siteId = candidate.value(QStringLiteral("siteId")).toString();
        if (siteId.isEmpty()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("siteId is required"));
            return {};
        }
        if (!authorize(requester, QStringLiteral("event_rule.manage"), siteId, e)) return {};
        RiskRuleSpec spec;
        if (!parseRiskRule(db_, candidate, spec, e)) return {};
        if (spec.version != 1) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("new risk rule version must be 1"));
            return {};
        }
        RuleSummary existing;
        if (loadRuleSummary(db_, spec.ruleId, existing)) {
            riskErr(e, QStringLiteral("CONFLICT"), QStringLiteral("risk rule already exists"));
            return {};
        }
        const QString ts = now();
        const QByteArray definitionJson = canonicalJson(spec.definition).toUtf8();
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk rule transaction failed"), true);
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        bool ok = prepare(db_,
            "INSERT INTO risk_rule(rule_id,site_id,area_id,current_version,enabled,created_by,created_at,updated_at) "
            "VALUES(?,?,?,1,?,?,?,?)", &stmt, nullptr);
        if (ok) {
            sqlite3_bind_text(stmt, 1, spec.ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, spec.siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, spec.areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 4, spec.enabled ? 1 : 0);
            sqlite3_bind_text(stmt, 5, requester.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 6, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 7, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok) {
            stmt = nullptr;
            ok = prepare(db_,
                "INSERT INTO risk_rule_version(rule_id,version,definition_json,checksum,incident_type,"
                "severity,window_seconds,dedup_window_seconds,leaf_count,created_at) VALUES(?,?,?,?,?,?,?,?,?,?)",
                &stmt, nullptr);
            if (ok) {
                sqlite3_bind_text(stmt, 1, spec.ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(stmt, 2, spec.version);
                sqlite3_bind_text(stmt, 3, definitionJson.constData(), definitionJson.size(), SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 4, spec.checksum.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 5, spec.incidentType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 6, spec.severity.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(stmt, 7, spec.windowSeconds);
                sqlite3_bind_int64(stmt, 8, spec.dedupWindowSeconds);
                sqlite3_bind_int(stmt, 9, spec.leafCount);
                sqlite3_bind_text(stmt, 10, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                ok = sqlite3_step(stmt) == SQLITE_DONE;
                sqlite3_finalize(stmt);
            }
        }
        if (ok) {
            stmt = nullptr;
            ok = prepare(db_,
                "INSERT INTO risk_rule_state(rule_id,site_id,area_id,version,active,leaf_state_json,"
                "trigger_sequence,recovery_failures,updated_at) VALUES(?,?,?,?,0,'{}',0,0,?)",
                &stmt, nullptr);
            if (ok) {
                sqlite3_bind_text(stmt, 1, spec.ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, spec.siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 3, spec.areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(stmt, 4, spec.version);
                sqlite3_bind_text(stmt, 5, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                ok = sqlite3_step(stmt) == SQLITE_DONE;
                sqlite3_finalize(stmt);
            }
        }
        if (!ok || !exec(db_, "COMMIT;", nullptr)) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            riskErr(e, QStringLiteral("CONFLICT"), QStringLiteral("risk rule could not be created"));
            return {};
        }
        audit(requester, QStringLiteral("RISK_RULE_CREATE"), QStringLiteral("RISK_RULE"),
              spec.ruleId, QStringLiteral("SUCCESS"), spec.siteId + QStringLiteral("/") + spec.areaId);

        emitSituationEvent(spec.siteId, QStringLiteral("RISK_RULE_CHANGED"), spec.ruleId,
                           QStringLiteral("low"), QStringLiteral("rule-created"));
        RuleSummary summary;
        if (!loadRuleSummary(db_, spec.ruleId, summary)) {
            riskErr(e, QStringLiteral("INTERNAL"), QStringLiteral("created risk rule could not be read"));
            return {};
        }
        return QJsonObject{{QStringLiteral("created"), true}, {QStringLiteral("rule"), ruleSummaryJson(summary)}};
    }

    if (method == QStringLiteral("risk.rule.update")) {
        static const QSet<QString> allowed{
            QStringLiteral("requesterUserId"), QStringLiteral("ruleId"), QStringLiteral("version"),
            QStringLiteral("siteId"), QStringLiteral("areaId"), QStringLiteral("enabled"),
            QStringLiteral("windowSeconds"), QStringLiteral("incidentType"), QStringLiteral("severity"),
            QStringLiteral("dedupWindowSeconds"), QStringLiteral("all"), QStringLiteral("any"),
            QStringLiteral("operator"), QStringLiteral("conditions"), QStringLiteral("cross_source_window")
        };
        if (!rejectUnknownParams(p, allowed, e)) return {};
        const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
        const QString ruleId = p.value(QStringLiteral("ruleId")).toString();
        if (requester.isEmpty() || ruleId.isEmpty()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId and ruleId are required"));
            return {};
        }
        RuleSummary current;
        if (!loadRuleSummary(db_, ruleId, current)) {
            riskErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("risk rule not found"));
            return {};
        }
        if (!authorize(requester, QStringLiteral("event_rule.manage"), current.siteId, e)) return {};
        if (p.contains(QStringLiteral("siteId")) && p.value(QStringLiteral("siteId")).toString() != current.siteId) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("siteId cannot be changed"));
            return {};
        }
        if (p.contains(QStringLiteral("areaId")) && p.value(QStringLiteral("areaId")).toString() != current.areaId) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("areaId cannot be changed"));
            return {};
        }
        if (p.contains(QStringLiteral("ruleId")) && p.value(QStringLiteral("ruleId")).toString() != ruleId) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("ruleId cannot be changed"));
            return {};
        }
        const int nextVersion = current.version + 1;
        if (p.contains(QStringLiteral("version"))) {
            qint64 supplied = 0;
            if (!integerValue(p.value(QStringLiteral("version")), supplied) || supplied != nextVersion) {
                riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("version does not match next version"));
                return {};
            }
        }
        QJsonObject candidate = current.definition;
        candidate.insert(QStringLiteral("ruleId"), ruleId);
        candidate.insert(QStringLiteral("siteId"), current.siteId);
        candidate.insert(QStringLiteral("areaId"), current.areaId);
        candidate.insert(QStringLiteral("version"), nextVersion);
        if (p.contains(QStringLiteral("enabled"))) {
            if (!p.value(QStringLiteral("enabled")).isBool()) {
                riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("enabled must be a boolean"));
                return {};
            }
            candidate.insert(QStringLiteral("enabled"), p.value(QStringLiteral("enabled")));
        }
        for (const QString& key : {QStringLiteral("windowSeconds"), QStringLiteral("incidentType"),
                                   QStringLiteral("severity"), QStringLiteral("dedupWindowSeconds")}) {
            if (p.contains(key)) candidate.insert(key, p.value(key));
        }
        const QStringList conditionKeys{QStringLiteral("all"), QStringLiteral("any"),
                                        QStringLiteral("operator"), QStringLiteral("conditions"),
                                        QStringLiteral("cross_source_window")};
        bool conditionUpdate = false;
        for (const QString& key : conditionKeys) {
            if (p.contains(key)) conditionUpdate = true;
        }
        if (conditionUpdate) {
            for (const QString& key : conditionKeys) candidate.remove(key);
            for (const QString& key : conditionKeys) {
                if (p.contains(key)) candidate.insert(key, p.value(key));
            }
        }
        RiskRuleSpec spec;
        if (!parseRiskRule(db_, candidate, spec, e)) return {};
        const QString ts = now();
        const QByteArray definitionJson = canonicalJson(spec.definition).toUtf8();
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk rule transaction failed"), true);
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        bool ok = prepare(db_,
            "INSERT INTO risk_rule_version(rule_id,version,definition_json,checksum,incident_type,"
            "severity,window_seconds,dedup_window_seconds,leaf_count,created_at) VALUES(?,?,?,?,?,?,?,?,?,?)",
            &stmt, nullptr);
        if (ok) {
            sqlite3_bind_text(stmt, 1, spec.ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 2, spec.version);
            sqlite3_bind_text(stmt, 3, definitionJson.constData(), definitionJson.size(), SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 4, spec.checksum.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 5, spec.incidentType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 6, spec.severity.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(stmt, 7, spec.windowSeconds);
            sqlite3_bind_int64(stmt, 8, spec.dedupWindowSeconds);
            sqlite3_bind_int(stmt, 9, spec.leafCount);
            sqlite3_bind_text(stmt, 10, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok) {
            stmt = nullptr;
            ok = prepare(db_, "UPDATE risk_rule SET current_version=?,enabled=?,updated_at=? WHERE rule_id=?",
                         &stmt, nullptr);
            if (ok) {
                sqlite3_bind_int(stmt, 1, spec.version);
                sqlite3_bind_int(stmt, 2, spec.enabled ? 1 : 0);
                sqlite3_bind_text(stmt, 3, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 4, spec.ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                ok = sqlite3_step(stmt) == SQLITE_DONE;
                sqlite3_finalize(stmt);
            }
        }
        if (ok) {
            stmt = nullptr;
            ok = prepare(db_,
                "UPDATE risk_rule_state SET version=?,active=0,condition_started_at=NULL,leaf_state_json='{}',"
                "context_hash='',last_error_code=NULL,updated_at=? WHERE rule_id=?", &stmt, nullptr);
            if (ok) {
                sqlite3_bind_int(stmt, 1, spec.version);
                sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 3, spec.ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                ok = sqlite3_step(stmt) == SQLITE_DONE;
                sqlite3_finalize(stmt);
            }
            if (ok && sqlite3_changes(db_) == 0) {
                stmt = nullptr;
                ok = prepare(db_,
                    "INSERT OR IGNORE INTO risk_rule_state(rule_id,site_id,area_id,version,active,"
                    "leaf_state_json,trigger_sequence,recovery_failures,updated_at) VALUES(?,?,?,?,0,'{}',0,0,?)",
                    &stmt, nullptr);
                if (ok) {
                    sqlite3_bind_text(stmt, 1, spec.ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                    sqlite3_bind_text(stmt, 2, spec.siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                    sqlite3_bind_text(stmt, 3, spec.areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                    sqlite3_bind_int(stmt, 4, spec.version);
                    sqlite3_bind_text(stmt, 5, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                    ok = sqlite3_step(stmt) == SQLITE_DONE;
                    sqlite3_finalize(stmt);
                }
            }
        }
        if (!ok || !exec(db_, "COMMIT;", nullptr)) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            riskErr(e, QStringLiteral("CONFLICT"), QStringLiteral("risk rule update failed"));
            return {};
        }
        audit(requester, QStringLiteral("RISK_RULE_UPDATE"), QStringLiteral("RISK_RULE"),
              spec.ruleId, QStringLiteral("SUCCESS"), QStringLiteral("v%1").arg(spec.version));

        emitSituationEvent(spec.siteId, QStringLiteral("RISK_RULE_CHANGED"), spec.ruleId,
                           QStringLiteral("low"), QStringLiteral("rule-updated"));
        RuleSummary summary;
        if (!loadRuleSummary(db_, spec.ruleId, summary)) {
            riskErr(e, QStringLiteral("INTERNAL"), QStringLiteral("updated risk rule could not be read"));
            return {};
        }
        return QJsonObject{{QStringLiteral("updated"), true}, {QStringLiteral("rule"), ruleSummaryJson(summary)}};
    }

    if (method == QStringLiteral("risk.rule.enable") || method == QStringLiteral("risk.rule.disable")) {
        static const QSet<QString> allowed{QStringLiteral("requesterUserId"), QStringLiteral("ruleId")};
        if (!rejectUnknownParams(p, allowed, e)) return {};
        const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
        const QString ruleId = p.value(QStringLiteral("ruleId")).toString();
        if (requester.isEmpty() || ruleId.isEmpty()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId and ruleId are required"));
            return {};
        }
        RuleSummary current;
        if (!loadRuleSummary(db_, ruleId, current)) {
            riskErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("risk rule not found"));
            return {};
        }
        if (!authorize(requester, QStringLiteral("event_rule.manage"), current.siteId, e)) return {};
        const bool enable = method == QStringLiteral("risk.rule.enable");
        const QString ts = now();
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk rule transaction failed"), true);
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        bool ok = prepare(db_, "UPDATE risk_rule SET enabled=?,updated_at=? WHERE rule_id=?", &stmt, nullptr);
        if (ok) {
            sqlite3_bind_int(stmt, 1, enable ? 1 : 0);
            sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
        }
        if (ok && !enable) {
            stmt = nullptr;
            ok = prepare(db_,
                "UPDATE risk_rule_state SET active=0,condition_started_at=NULL,leaf_state_json='{}',"
                "context_hash='',last_error_code=NULL,updated_at=? WHERE rule_id=?", &stmt, nullptr);
            if (ok) {
                sqlite3_bind_text(stmt, 1, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                ok = sqlite3_step(stmt) == SQLITE_DONE;
                sqlite3_finalize(stmt);
            }
        } else if (ok && enable) {
            stmt = nullptr;
            ok = prepare(db_,
                "INSERT OR IGNORE INTO risk_rule_state(rule_id,site_id,area_id,version,active,"
                "leaf_state_json,trigger_sequence,recovery_failures,updated_at) VALUES(?,?,?,?,0,'{}',0,0,?)",
                &stmt, nullptr);
            if (ok) {
                sqlite3_bind_text(stmt, 1, ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, current.siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 3, current.areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(stmt, 4, current.version);
                sqlite3_bind_text(stmt, 5, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                ok = sqlite3_step(stmt) == SQLITE_DONE;
                sqlite3_finalize(stmt);
            }
        }
        if (!ok || !exec(db_, "COMMIT;", nullptr)) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk rule state update failed"), true);
            return {};
        }
        audit(requester, enable ? QStringLiteral("RISK_RULE_ENABLE") : QStringLiteral("RISK_RULE_DISABLE"),
              QStringLiteral("RISK_RULE"), ruleId, QStringLiteral("SUCCESS"));
        emitSituationEvent(current.siteId, QStringLiteral("RISK_RULE_CHANGED"), ruleId,
                           QStringLiteral("low"), enable ? QStringLiteral("rule-enabled") : QStringLiteral("rule-disabled"));
        return QJsonObject{{QStringLiteral("ruleId"), ruleId},
                           {QStringLiteral("version"), current.version},
                           {QStringLiteral("enabled"), enable}};
    }

    if (method == QStringLiteral("risk.rule.list")) {
        static const QSet<QString> allowed{
            QStringLiteral("requesterUserId"), QStringLiteral("siteId"), QStringLiteral("limit")
        };
        if (!rejectUnknownParams(p, allowed, e)) return {};
        const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
        if (requester.isEmpty()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId is required"));
            return {};
        }
        const QString siteId = p.value(QStringLiteral("siteId")).toString();
        if (!siteId.isEmpty() && !safeId(siteId)) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("siteId is invalid"));
            return {};
        }
        if (!authorize(requester, QStringLiteral("event_rule.manage"), siteId, e)) return {};
        qint64 limit = 100;
        if (!integerParam(p, QStringLiteral("limit"), 100, 1, 500, limit, e)) return {};
        const QString sql = siteId.isEmpty()
            ? QStringLiteral("SELECT rule_id FROM risk_rule ORDER BY site_id,rule_id LIMIT ?")
            : QStringLiteral("SELECT rule_id FROM risk_rule WHERE site_id=? ORDER BY rule_id LIMIT ?");
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, sql, &stmt, nullptr)) {
            riskErr(e, QStringLiteral("INTERNAL"), QStringLiteral("risk rule list failed"));
            return {};
        }
        int index = 1;
        if (!siteId.isEmpty()) sqlite3_bind_text(stmt, index++, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, index, limit);
        QJsonArray rules;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            RuleSummary summary;
            if (!loadRuleSummary(db_, colText(stmt, 0), summary)) continue;
            if (!isRoot(requester) && !userInSite(requester, summary.siteId)) continue;
            rules.append(ruleSummaryJson(summary));
        }
        sqlite3_finalize(stmt);
        return QJsonObject{{QStringLiteral("rules"), rules}, {QStringLiteral("count"), rules.size()}};
    }

    if (method == QStringLiteral("risk.state.get")) {
        static const QSet<QString> allowed{QStringLiteral("requesterUserId"), QStringLiteral("ruleId")};
        if (!rejectUnknownParams(p, allowed, e)) return {};
        const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
        const QString ruleId = p.value(QStringLiteral("ruleId")).toString();
        if (requester.isEmpty() || ruleId.isEmpty()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId and ruleId are required"));
            return {};
        }
        RuleSummary rule;
        if (!loadRuleSummary(db_, ruleId, rule)) {
            riskErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("risk rule not found"));
            return {};
        }
        if (!authorize(requester, QStringLiteral("event_rule.manage"), rule.siteId, e)) return {};
        RiskRuleSpec spec;
        if (!parseRiskRule(db_, rule.definition, spec, e)) return {};
        RuleState state;
        loadRuleState(db_, ruleId, state);
        return QJsonObject{{QStringLiteral("state"), ruleStateJson(rule, state, spec)}};
    }

    if (method == QStringLiteral("risk.trigger.list")) {
        static const QSet<QString> allowed{
            QStringLiteral("requesterUserId"), QStringLiteral("siteId"), QStringLiteral("areaId"),
            QStringLiteral("ruleId"), QStringLiteral("limit")
        };
        if (!rejectUnknownParams(p, allowed, e)) return {};
        const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
        if (requester.isEmpty()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId is required"));
            return {};
        }
        const QString siteId = p.value(QStringLiteral("siteId")).toString();
        const QString areaId = p.value(QStringLiteral("areaId")).toString();
        const QString ruleId = p.value(QStringLiteral("ruleId")).toString();
        if ((!siteId.isEmpty() && !safeId(siteId)) || (!areaId.isEmpty() && !safeId(areaId))
            || (!ruleId.isEmpty() && !safeId(ruleId))) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("query filter is invalid"));
            return {};
        }
        if (!authorize(requester, QStringLiteral("telemetry.view"), siteId, e)) return {};
        qint64 limit = 100;
        if (!integerParam(p, QStringLiteral("limit"), 100, 1, 500, limit, e)) return {};
        QStringList conditions;
        if (!siteId.isEmpty()) conditions.append(QStringLiteral("site_id=?"));
        if (!areaId.isEmpty()) conditions.append(QStringLiteral("area_id=?"));
        if (!ruleId.isEmpty()) conditions.append(QStringLiteral("rule_id=?"));
        const QString where = conditions.isEmpty() ? QStringLiteral("1=1") : conditions.join(QStringLiteral(" AND "));
        const QString sql = QStringLiteral("SELECT %1 FROM risk_trigger WHERE %2 ORDER BY trigger_time DESC,created_at DESC,id DESC LIMIT ?")
                                .arg(QString::fromLatin1(kTriggerColumns), where);
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, sql, &stmt, nullptr)) {
            riskErr(e, QStringLiteral("INTERNAL"), QStringLiteral("risk trigger query failed"));
            return {};
        }
        int index = 1;
        if (!siteId.isEmpty()) sqlite3_bind_text(stmt, index++, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (!areaId.isEmpty()) sqlite3_bind_text(stmt, index++, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (!ruleId.isEmpty()) sqlite3_bind_text(stmt, index++, ruleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, index, limit + 1);
        QJsonArray triggers;
        bool truncated = false;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QJsonObject trigger = triggerRowJson(stmt);
            if (!isRoot(requester) && !userInSite(requester, trigger.value(QStringLiteral("siteId")).toString())) continue;
            if (triggers.size() >= limit) {
                truncated = true;
                break;
            }
            triggers.append(trigger);
        }
        sqlite3_finalize(stmt);
        return QJsonObject{{QStringLiteral("triggers"), triggers},
                           {QStringLiteral("count"), triggers.size()},
                           {QStringLiteral("truncated"), truncated}};
    }

    if (method == QStringLiteral("risk.evaluate") || method == QStringLiteral("risk.trigger.commit")) {
        const bool commitOnly = method == QStringLiteral("risk.trigger.commit");
        static const QSet<QString> allowed{
            QStringLiteral("requesterUserId"), QStringLiteral("ruleId"), QStringLiteral("siteId"),
            QStringLiteral("areaId"), QStringLiteral("evalTime")
        };
        if (!rejectUnknownParams(p, allowed, e)) return {};
        const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
        if (requester.isEmpty()) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId is required"));
            return {};
        }
        QDateTime evalTime = QDateTime::currentDateTimeUtc();
        if (p.contains(QStringLiteral("evalTime")) && !p.value(QStringLiteral("evalTime")).isNull()) {
            if (!parseUtcTimestamp(p.value(QStringLiteral("evalTime")).toString(), evalTime)) {
                riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("evalTime must be UTC ISO 8601"));
                return {};
            }
        }
        const QString evalText = isoString(evalTime);
        const QString ruleId = p.value(QStringLiteral("ruleId")).toString();
        if (commitOnly || !ruleId.isEmpty()) {
            if (ruleId.isEmpty()) {
                riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("ruleId is required"));
                return {};
            }
            RuleSummary rule;
            if (!loadRuleSummary(db_, ruleId, rule)) {
                riskErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("risk rule not found"));
                return {};
            }
            if (!authorize(requester, QStringLiteral("event_rule.manage"), rule.siteId, e)) return {};
            if (!rule.enabled) {
                riskErr(e, QStringLiteral("CONFLICT"), QStringLiteral("risk rule is disabled"));
                return {};
            }
            if (p.contains(QStringLiteral("siteId"))
                && p.value(QStringLiteral("siteId")).toString() != rule.siteId) {
                riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("siteId does not match rule"));
                return {};
            }
            if (p.contains(QStringLiteral("areaId"))
                && p.value(QStringLiteral("areaId")).toString() != rule.areaId) {
                riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("areaId does not match rule"));
                return {};
            }
            if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
                riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk evaluation transaction failed"), true);
                return {};
            }
            QJsonObject evaluation;
            if (!evaluateOneRiskRule(rule.ruleId, rule.version, rule.definition, evalText, evaluation, e)) {
                sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
                return {};
            }
            if (!exec(db_, "COMMIT;", nullptr)) {
                sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
                riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk evaluation commit failed"), true);
                return {};
            }
            if (commitOnly) {
                return QJsonObject{
                    {QStringLiteral("committed"), evaluation.value(QStringLiteral("triggerCreated")).toBool()
                         || evaluation.value(QStringLiteral("deduped")).toBool()},
                    {QStringLiteral("evaluation"), evaluation},
                    {QStringLiteral("evalTime"), evalText}
                };
            }
            return QJsonObject{{QStringLiteral("evaluated"), 1},
                               {QStringLiteral("evaluations"), QJsonArray{evaluation}},
                               {QStringLiteral("evalTime"), evalText}};
        }

        const QString siteId = p.value(QStringLiteral("siteId")).toString();
        const QString areaId = p.value(QStringLiteral("areaId")).toString();
        if (!safeId(siteId) || !safeId(areaId)) {
            riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("siteId and areaId are required"));
            return {};
        }
        if (!authorize(requester, QStringLiteral("event_rule.manage"), siteId, e)) return {};
        if (!areaBelongsToSite(db_, areaId, siteId)) {
            riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("areaId does not belong to siteId"));
            return {};
        }
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_,
            "SELECT r.rule_id,r.current_version,v.definition_json FROM risk_rule r "
            "JOIN risk_rule_version v ON v.rule_id=r.rule_id AND v.version=r.current_version "
            "WHERE r.site_id=? AND r.area_id=? AND r.enabled=1 ORDER BY r.rule_id LIMIT 101",
            &stmt, nullptr)) {
            riskErr(e, QStringLiteral("INTERNAL"), QStringLiteral("risk rule query failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        struct Pending { QString ruleId; int version; QJsonObject definition; };
        QVector<Pending> pending;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            if (pending.size() >= 100) {
                sqlite3_finalize(stmt);
                riskErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("too many enabled rules in area"));
                return {};
            }
            pending.append({colText(stmt, 0), static_cast<int>(colInt(stmt, 1)),
                            QJsonDocument::fromJson(colText(stmt, 2).toUtf8()).object()});
        }
        sqlite3_finalize(stmt);
        QJsonArray evaluations;
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk evaluation transaction failed"), true);
            return {};
        }
        for (const Pending& item : pending) {
            QJsonObject evaluation;
            if (!evaluateOneRiskRule(item.ruleId, item.version, item.definition, evalText, evaluation, e)) {
                sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
                return {};
            }
            evaluations.append(evaluation);
        }
        if (!exec(db_, "COMMIT;", nullptr)) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            riskErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("risk evaluation commit failed"), true);
            return {};
        }
        return QJsonObject{{QStringLiteral("evaluated"), evaluations.size()},
                           {QStringLiteral("evaluations"), evaluations},
                           {QStringLiteral("evalTime"), evalText}};
    }

    riskErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown risk method"));
    return {};
}

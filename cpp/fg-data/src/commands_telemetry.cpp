#include "data_store.h"
#include "crypto.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QTimeZone>
#include <QVector>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace {

constexpr qint64 kMaxQueryRangeSeconds = 31LL * 24 * 60 * 60;
constexpr int kDefaultSampleQueryLimit = 100;
constexpr int kMaxSampleQueryLimit = 5000;
constexpr int kMaxSummarySeries = 100;
constexpr int kMaxSummaryBuckets = 1000;
constexpr int kMaxSummaryRowsPerSeries = 10000;
constexpr qint64 kCursorLifetimeSeconds = 900;
constexpr qint64 kDefaultTelemetryRetentionDays = 30;
constexpr qint64 kDefaultIngressRetentionDays = 7;

const char* kSampleColumns =
    "id,sample_id,source_id,source_point_id,point_code,observed_at,received_at,value_type,"
    "numeric_value,text_value,boolean_value,unit,quality,sequence,message_id,ingress_message_id,"
    "value_hash,created_at";

void telemetryErr(ProjectError& e, const QString& code, const QString& message, bool retryable = false) {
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

QJsonValue nullableText(sqlite3_stmt* stmt, int col) {
    if (sqlite3_column_type(stmt, col) == SQLITE_NULL) return QJsonValue(QJsonValue::Null);
    return QJsonValue(colText(stmt, col));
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

QString computeValueHash(const QString& valueType, const QJsonValue& value,
                         const QString& unit, const QString& quality) {
    QJsonObject canonical{
        {QStringLiteral("valueType"), valueType},
        {QStringLiteral("value"), value},
        {QStringLiteral("unit"), unit.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(unit)},
        {QStringLiteral("quality"), quality}
    };
    return fgSha256Hex(QJsonDocument(canonical).toJson(QJsonDocument::Compact));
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
    if (value.isDouble()) {
        ok = integerValue(value, parsed);
    } else if (value.isString()) {
        parsed = value.toString().trimmed().toLongLong(&ok);
    }
    if (!ok || parsed < minimum || parsed > maximum) {
        telemetryErr(e, QStringLiteral("BAD_REQUEST"), key + QStringLiteral(" is invalid"));
        return false;
    }
    out = parsed;
    return true;
}

bool stringListParam(const QJsonObject& p, const QString& singular, const QString& plural,
                     QStringList& out, ProjectError& e) {
    auto appendOne = [&](const QJsonValue& value) -> bool {
        if (!value.isString()) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), plural + QStringLiteral(" must contain strings"));
            return false;
        }
        const QString item = value.toString();
        if (!safeId(item)) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), plural + QStringLiteral(" contains an invalid value"));
            return false;
        }
        if (!out.contains(item)) out.append(item);
        if (out.size() > 100) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), plural + QStringLiteral(" contains too many values"));
            return false;
        }
        return true;
    };
    if (p.contains(singular) && !p.value(singular).isNull()) {
        if (!appendOne(p.value(singular))) return false;
    }
    if (p.contains(plural)) {
        if (!p.value(plural).isArray()) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), plural + QStringLiteral(" must be an array"));
            return false;
        }
        for (const QJsonValue& item : p.value(plural).toArray()) {
            if (!appendOne(item)) return false;
        }
    }
    return true;
}

bool rejectUnknownParams(const QJsonObject& p, const QSet<QString>& allowed, ProjectError& e) {
    for (auto it = p.begin(); it != p.end(); ++it) {
        if (!allowed.contains(it.key())) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("request contains an unsupported field"));
            return false;
        }
    }
    return true;
}

struct PointDefinition {
    QString id;
    QString code;
    QString dataType;
    QString unit;
    bool hasMinimum = false;
    bool hasMaximum = false;
    double minimum = 0;
    double maximum = 0;
    qint64 maxLength = 0;
    QJsonArray enumValues;
};

bool loadPointDefinition(sqlite3* db, const QString& sourceId, const QString& code, PointDefinition& out) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db,
              "SELECT id,code,data_type,unit,minimum,maximum,max_length,enum_values_json "
              "FROM source_point WHERE source_id=? AND code=?",
              &stmt)) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, code.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    if (found) {
        out.id = colText(stmt, 0);
        out.code = colText(stmt, 1);
        out.dataType = colText(stmt, 2);
        out.unit = sqlite3_column_type(stmt, 3) == SQLITE_NULL ? QString() : colText(stmt, 3);
        out.hasMinimum = sqlite3_column_type(stmt, 4) != SQLITE_NULL;
        out.minimum = out.hasMinimum ? sqlite3_column_double(stmt, 4) : 0;
        out.hasMaximum = sqlite3_column_type(stmt, 5) != SQLITE_NULL;
        out.maximum = out.hasMaximum ? sqlite3_column_double(stmt, 5) : 0;
        out.maxLength = sqlite3_column_type(stmt, 6) == SQLITE_NULL ? 0 : colInt(stmt, 6);
        out.enumValues = QJsonDocument::fromJson(colText(stmt, 7).toUtf8()).array();
    }
    sqlite3_finalize(stmt);
    return found;
}

struct ScalarValue {
    QString valueType;
    double numericNumber = 0;
    qint64 numericInteger = 0;
    QString text;
    bool boolean = false;
    QString unit;
    QString quality;
    QString valueHash;
};

bool validateScalar(const PointDefinition& def, const QJsonValue& valueJson,
                    const QJsonValue& unitJson, const QString& quality,
                    ScalarValue& out, ProjectError& e) {
    if (quality != QStringLiteral("GOOD") && quality != QStringLiteral("UNCERTAIN")
        && quality != QStringLiteral("BAD")) {
        telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry quality is invalid"));
        return false;
    }
    out = ScalarValue{};
    out.valueType = def.dataType;
    out.quality = quality;
    out.unit = def.unit;
    if (!def.unit.isEmpty()) {
        if (!unitJson.isString() || unitJson.toString() != def.unit) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"),
                         QStringLiteral("telemetry unit does not match SourceType"));
            return false;
        }
    } else if (unitJson.isString() && !unitJson.toString().isEmpty()) {
        telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry unit is not allowed"));
        return false;
    }

    QJsonValue normalizedValue;
    if (def.dataType == QStringLiteral("number")) {
        double number = 0;
        if (!finiteDouble(valueJson, number)) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry point type is invalid"));
            return false;
        }
        if ((def.hasMinimum && number < def.minimum) || (def.hasMaximum && number > def.maximum)) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry value is out of range"));
            return false;
        }
        out.numericNumber = number;
        normalizedValue = QJsonValue(number);
    } else if (def.dataType == QStringLiteral("integer")) {
        qint64 number = 0;
        if (!integerValue(valueJson, number)) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry point type is invalid"));
            return false;
        }
        if ((def.hasMinimum && static_cast<double>(number) < def.minimum)
            || (def.hasMaximum && static_cast<double>(number) > def.maximum)) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry value is out of range"));
            return false;
        }
        out.numericInteger = number;
        out.numericNumber = static_cast<double>(number);
        normalizedValue = QJsonValue(number);
    } else if (def.dataType == QStringLiteral("boolean")) {
        if (!valueJson.isBool()) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry point type is invalid"));
            return false;
        }
        out.boolean = valueJson.toBool();
        normalizedValue = QJsonValue(out.boolean);
    } else if (def.dataType == QStringLiteral("string")) {
        if (!valueJson.isString()) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry point type is invalid"));
            return false;
        }
        const QString text = valueJson.toString();
        const qint64 maximum = def.maxLength > 0 ? def.maxLength : 1024;
        if (text.size() > maximum) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry string is too long"));
            return false;
        }
        if (!def.enumValues.isEmpty() && !def.enumValues.contains(valueJson)) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry string is not in enum"));
            return false;
        }
        out.text = text;
        normalizedValue = QJsonValue(text);
    } else {
        telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry point definition is invalid"));
        return false;
    }
    out.valueHash = computeValueHash(out.valueType, normalizedValue, out.unit, out.quality);
    return true;
}

struct SampleInput {
    QString id;
    QString sampleId;
    QString sourceId;
    QString sourcePointId;
    QString pointCode;
    QString siteId;
    QString areaId;
    QString observedAt;
    QString receivedAt;
    ScalarValue scalar;
    bool hasSequence = false;
    qint64 sequence = 0;
    QString messageId;
    QString ingressMessageId;
    QString createdAt;
};

struct ExistingSample {
    QString id;
    QString sourcePointId;
    QString observedAt;
    QString valueHash;
};

bool lookupSampleById(sqlite3* db, const QString& sourceId, const QString& sampleId, ExistingSample& out) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db,
              "SELECT id,source_point_id,observed_at,value_hash FROM telemetry_sample "
              "WHERE source_id=? AND sample_id=?",
              &stmt)) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, sampleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    if (found) {
        out.id = colText(stmt, 0);
        out.sourcePointId = colText(stmt, 1);
        out.observedAt = colText(stmt, 2);
        out.valueHash = colText(stmt, 3);
    }
    sqlite3_finalize(stmt);
    return found;
}

bool lookupFallbackSample(sqlite3* db, const SampleInput& sample, ExistingSample& out) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db,
              "SELECT id FROM telemetry_sample WHERE source_id=? AND source_point_id=? "
              "AND observed_at=? AND value_hash=? AND sample_id IS NULL",
              &stmt)) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, sample.sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, sample.sourcePointId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, sample.observedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, sample.scalar.valueHash.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    if (found) out.id = colText(stmt, 0);
    sqlite3_finalize(stmt);
    return found;
}

bool insertSampleRow(sqlite3* db, const SampleInput& sample, int& rc) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db,
              "INSERT INTO telemetry_sample(id,sample_id,source_id,source_point_id,point_code,site_id,area_id,"
              "observed_at,received_at,value_type,numeric_value,text_value,boolean_value,unit,quality,sequence,"
              "message_id,ingress_message_id,value_hash,created_at) "
              "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
              &stmt)) {
        rc = SQLITE_ERROR;
        return false;
    }
    sqlite3_bind_text(stmt, 1, sample.id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (sample.sampleId.isEmpty()) sqlite3_bind_null(stmt, 2);
    else sqlite3_bind_text(stmt, 2, sample.sampleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, sample.sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, sample.sourcePointId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, sample.pointCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, sample.siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 7, sample.areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 8, sample.observedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 9, sample.receivedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 10, sample.scalar.valueType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (sample.scalar.valueType == QStringLiteral("number")) {
        sqlite3_bind_double(stmt, 11, sample.scalar.numericNumber);
    } else if (sample.scalar.valueType == QStringLiteral("integer")) {
        sqlite3_bind_double(stmt, 11, static_cast<double>(sample.scalar.numericInteger));
    } else {
        sqlite3_bind_null(stmt, 11);
    }
    if (sample.scalar.valueType == QStringLiteral("string")) {
        sqlite3_bind_text(stmt, 12, sample.scalar.text.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    } else {
        sqlite3_bind_null(stmt, 12);
    }
    if (sample.scalar.valueType == QStringLiteral("boolean")) {
        sqlite3_bind_int(stmt, 13, sample.scalar.boolean ? 1 : 0);
    } else {
        sqlite3_bind_null(stmt, 13);
    }
    if (sample.scalar.unit.isEmpty()) sqlite3_bind_null(stmt, 14);
    else sqlite3_bind_text(stmt, 14, sample.scalar.unit.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 15, sample.scalar.quality.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (sample.hasSequence) sqlite3_bind_int64(stmt, 16, sample.sequence);
    else sqlite3_bind_null(stmt, 16);
    sqlite3_bind_text(stmt, 17, sample.messageId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 18, sample.ingressMessageId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 19, sample.scalar.valueHash.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 20, sample.createdAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE;
}

enum class SampleOutcome { Inserted, Duplicate, Conflict, Error };

SampleOutcome insertNormalizedSample(sqlite3* db, const SampleInput& sample, ExistingSample& existing) {
    auto classify = [&](const ExistingSample& row) -> SampleOutcome {
        return row.sourcePointId == sample.sourcePointId
                && row.observedAt == sample.observedAt
                && row.valueHash == sample.scalar.valueHash
            ? SampleOutcome::Duplicate : SampleOutcome::Conflict;
    };
    if (!sample.sampleId.isEmpty()) {
        if (lookupSampleById(db, sample.sourceId, sample.sampleId, existing)) {
            return classify(existing);
        }
    } else if (lookupFallbackSample(db, sample, existing)) {
        return SampleOutcome::Duplicate;
    }

    int rc = SQLITE_ERROR;
    if (insertSampleRow(db, sample, rc)) return SampleOutcome::Inserted;
    if (rc == SQLITE_CONSTRAINT) {
        if (!sample.sampleId.isEmpty()) {
            if (lookupSampleById(db, sample.sourceId, sample.sampleId, existing)) {
                return classify(existing);
            }
        } else if (lookupFallbackSample(db, sample, existing)) {
            return SampleOutcome::Duplicate;
        }
    }
    return SampleOutcome::Error;
}

QJsonObject sampleJson(sqlite3_stmt* stmt) {
    const QString valueType = colText(stmt, 7);
    QJsonValue numeric(QJsonValue::Null);
    if (sqlite3_column_type(stmt, 8) != SQLITE_NULL) {
        numeric = valueType == QStringLiteral("integer")
            ? QJsonValue(static_cast<qint64>(std::llround(sqlite3_column_double(stmt, 8))))
            : QJsonValue(sqlite3_column_double(stmt, 8));
    }
    QJsonValue booleanValue(QJsonValue::Null);
    if (sqlite3_column_type(stmt, 10) != SQLITE_NULL) {
        booleanValue = QJsonValue(sqlite3_column_int(stmt, 10) != 0);
    }
    return QJsonObject{
        {QStringLiteral("id"), colText(stmt, 0)},
        {QStringLiteral("sampleId"), nullableText(stmt, 1)},
        {QStringLiteral("sourceId"), colText(stmt, 2)},
        {QStringLiteral("sourcePointId"), colText(stmt, 3)},
        {QStringLiteral("pointCode"), colText(stmt, 4)},
        {QStringLiteral("observedAt"), colText(stmt, 5)},
        {QStringLiteral("receivedAt"), colText(stmt, 6)},
        {QStringLiteral("valueType"), valueType},
        {QStringLiteral("numericValue"), numeric},
        {QStringLiteral("textValue"), nullableText(stmt, 9)},
        {QStringLiteral("booleanValue"), booleanValue},
        {QStringLiteral("unit"), nullableText(stmt, 11)},
        {QStringLiteral("quality"), colText(stmt, 12)},
        {QStringLiteral("sequence"), sqlite3_column_type(stmt, 13) == SQLITE_NULL
             ? QJsonValue(QJsonValue::Null) : QJsonValue(colInt(stmt, 13))},
        {QStringLiteral("messageId"), colText(stmt, 14)},
        {QStringLiteral("ingressMessageId"), colText(stmt, 15)},
        {QStringLiteral("valueHash"), colText(stmt, 16)},
        {QStringLiteral("createdAt"), colText(stmt, 17)}
    };
}

QJsonObject loadSampleById(sqlite3* db, const QString& sampleId) {
    sqlite3_stmt* stmt = nullptr;
    const QString sql = QStringLiteral("SELECT %1 FROM telemetry_sample WHERE id=?").arg(QString::fromLatin1(kSampleColumns));
    if (!prep(db, sql, &stmt)) return {};
    sqlite3_bind_text(stmt, 1, sampleId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    QJsonObject out;
    if (sqlite3_step(stmt) == SQLITE_ROW) out = sampleJson(stmt);
    sqlite3_finalize(stmt);
    return out;
}

bool manifestDeclaresPoint(const QJsonObject& manifest, const QString& code) {
    for (const QJsonValue& value : manifest.value(QStringLiteral("points")).toArray()) {
        if (value.isObject() && value.toObject().value(QStringLiteral("code")).toString() == code) return true;
    }
    return false;
}

QHash<QString, QJsonObject> eventMappingsFromManifest(const QJsonObject& manifest) {
    QHash<QString, QJsonObject> out;
    for (const QJsonValue& value : manifest.value(QStringLiteral("eventMappings")).toArray()) {
        if (!value.isObject()) continue;
        const QJsonObject mapping = value.toObject();
        const QString type = mapping.value(QStringLiteral("eventType")).toString();
        if (!type.isEmpty()) out.insert(type, mapping);
    }
    return out;
}

struct SourceRuntime {
    QString sourceType;
    int sourceTypeVersion = 0;
    QString siteId;
    QString areaId;
    bool enabled = false;
    QJsonObject manifest;
};

bool loadSourceRuntime(sqlite3* db, const QString& sourceId, SourceRuntime& out) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db,
              "SELECT s.source_type,s.source_type_version,s.site_id,s.area_id,s.enabled,v.manifest_json "
              "FROM source s JOIN source_type_version v ON v.source_type=s.source_type "
              "AND v.version=s.source_type_version WHERE s.id=?",
              &stmt)) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    if (found) {
        out.sourceType = colText(stmt, 0);
        out.sourceTypeVersion = static_cast<int>(colInt(stmt, 1));
        out.siteId = colText(stmt, 2);
        out.areaId = colText(stmt, 3);
        out.enabled = sqlite3_column_int(stmt, 4) == 1;
        const QJsonDocument document = QJsonDocument::fromJson(colText(stmt, 5).toUtf8());
        out.manifest = document.isObject() ? document.object() : QJsonObject{};
    }
    sqlite3_finalize(stmt);
    return found;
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
        double minimum = 0, maximum = 0;
        if ((schema.contains(QStringLiteral("minimum")) && finiteDouble(schema.value(QStringLiteral("minimum")), minimum)
             && static_cast<double>(number) < minimum)
            || (schema.contains(QStringLiteral("maximum")) && finiteDouble(schema.value(QStringLiteral("maximum")), maximum)
                && static_cast<double>(number) > maximum)) {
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
        double minimum = 0, maximum = 0;
        if ((schema.contains(QStringLiteral("minimum")) && finiteDouble(schema.value(QStringLiteral("minimum")), minimum)
             && number < minimum)
            || (schema.contains(QStringLiteral("maximum")) && finiteDouble(schema.value(QStringLiteral("maximum")), maximum)
                && number > maximum)) {
            reason = QStringLiteral("number is out of range");
            return false;
        }
        return true;
    }
    reason = QStringLiteral("unknown schema dataType");
    return false;
}

bool validateEventAttributes(const QJsonObject& attributes, const QJsonObject& schema) {
    for (auto it = attributes.begin(); it != attributes.end(); ++it) {
        if (!schema.contains(it.key())) return false;
        QString reason;
        if (!validateSchemaValue(schema.value(it.key()).toObject(), it.value(), reason)) return false;
    }
    return true;
}

bool updateIngressState(sqlite3* db, const QString& ingressMessageId, const QString& status,
                        const QString& errorCode, const QString& processedAt) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, "UPDATE ingress_message SET status=?,error_code=?,processed_at=? WHERE id=?", &stmt)) return false;
    sqlite3_bind_text(stmt, 1, status.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (errorCode.isEmpty()) sqlite3_bind_null(stmt, 2);
    else sqlite3_bind_text(stmt, 2, errorCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (processedAt.isEmpty()) sqlite3_bind_null(stmt, 3);
    else sqlite3_bind_text(stmt, 3, processedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, ingressMessageId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

bool updateNormalizeHealth(sqlite3* db, const QString& sourceId, double latencyMs,
                           bool success, const QString& errorCode) {
    if (sourceId.isEmpty()) return true;
    const QString ts = isoString(QDateTime::currentDateTimeUtc());
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, "INSERT OR IGNORE INTO source_health(source_id,credential_status,updated_at) VALUES(?, 'NONE', ?)", &stmt))
        return false;
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (!success) {
        if (!prep(db,
                  "UPDATE source_health SET processing_failures=processing_failures+1,last_error_code=?,updated_at=? WHERE source_id=?",
                  &stmt)) return false;
        sqlite3_bind_text(stmt, 1, errorCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        return ok;
    }
    qint64 processed = 0;
    double average = 0;
    if (!prep(db,
              "SELECT (SELECT COUNT(*) FROM ingress_message WHERE source_id=? AND status IN ('NORMALIZED','PROCESSED') AND processed_at IS NOT NULL),"
              "average_normalize_latency FROM source_health WHERE source_id=?",
              &stmt)) return false;
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        processed = colInt(stmt, 0);
        average = sqlite3_column_double(stmt, 1);
    }
    sqlite3_finalize(stmt);
    const double updated = processed > 1
        ? (average * static_cast<double>(processed - 1) + latencyMs) / static_cast<double>(processed)
        : latencyMs;
    if (!prep(db, "UPDATE source_health SET average_normalize_latency=?,updated_at=? WHERE source_id=?", &stmt)) return false;
    sqlite3_bind_double(stmt, 1, updated);
    sqlite3_bind_text(stmt, 2, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

struct IngressRow {
    QString id;
    QString sourceId;
    QString messageId;
    QString messageKind;
    QString sourceType;
    int sourceTypeVersion = 0;
    QString siteId;
    QString areaId;
    bool hasSequence = false;
    qint64 sequence = 0;
    QString observedAt;
    QByteArray rawBody;
    QString receivedAt;
    QString status;
    QString errorCode;
};

bool loadIngressRow(sqlite3* db, const QString& ingressMessageId, IngressRow& out) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db,
              "SELECT id,source_id,message_id,message_kind,source_type,source_type_version,site_id,area_id,"
              "sequence,observed_at,raw_body,received_at,status,error_code FROM ingress_message WHERE id=?",
              &stmt)) return false;
    sqlite3_bind_text(stmt, 1, ingressMessageId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    if (found) {
        out.id = colText(stmt, 0);
        out.sourceId = colText(stmt, 1);
        out.messageId = colText(stmt, 2);
        out.messageKind = colText(stmt, 3);
        out.sourceType = colText(stmt, 4);
        out.sourceTypeVersion = static_cast<int>(colInt(stmt, 5));
        out.siteId = colText(stmt, 6);
        out.areaId = colText(stmt, 7);
        out.hasSequence = sqlite3_column_type(stmt, 8) != SQLITE_NULL;
        out.sequence = out.hasSequence ? colInt(stmt, 8) : 0;
        out.observedAt = colText(stmt, 9);
        if (sqlite3_column_type(stmt, 10) != SQLITE_NULL) {
            const auto* data = static_cast<const char*>(sqlite3_column_blob(stmt, 10));
            out.rawBody = QByteArray(data ? data : "", sqlite3_column_bytes(stmt, 10));
        }
        out.receivedAt = colText(stmt, 11);
        out.status = colText(stmt, 12);
        out.errorCode = sqlite3_column_type(stmt, 13) == SQLITE_NULL ? QString() : colText(stmt, 13);
    }
    sqlite3_finalize(stmt);
    return found;
}

struct EventInput {
    QString id;
    QString ingressMessageId;
    QString messageId;
    QString sourceId;
    QString siteId;
    QString areaId;
    QString eventType;
    QString severity;
    QString rawCode;
    QString sourceEventId;
    QString sourceOccurredAt;
    QString receivedAt;
    QString effectiveEventTime;
    QString dedupKey;
    QString valueHash;
    QString payloadJson;
    QString createdAt;
};

bool insertStandardEvent(sqlite3* db, const EventInput& event, bool& inserted, ProjectError& e) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, "SELECT id,value_hash FROM standard_event_v3 WHERE dedup_key=?", &stmt)) {
        telemetryErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("event storage is unavailable"), true);
        return false;
    }
    sqlite3_bind_text(stmt, 1, event.dedupKey.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const QString existingHash = colText(stmt, 1);
        sqlite3_finalize(stmt);
        if (existingHash != event.valueHash) {
            telemetryErr(e, QStringLiteral("CONFLICT"), QStringLiteral("standard event conflict"));
            return false;
        }
        inserted = false;
        return true;
    }
    sqlite3_finalize(stmt);
    if (!prep(db,
              "INSERT INTO standard_event_v3(id,ingress_message_id,message_id,source_id,site_id,area_id,"
              "source_point_id,point_code,event_type,severity,raw_code,source_event_id,source_occurred_at,"
              "received_at,effective_event_time,dedup_key,value_hash,payload_json,processing_status,created_at) "
              "VALUES(?,?,?,?,?,?,NULL,NULL,?,?,?,?,?,?,?,?,?,?,'NORMALIZED',?)",
              &stmt)) {
        telemetryErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("event storage is unavailable"), true);
        return false;
    }
    sqlite3_bind_text(stmt, 1, event.id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, event.ingressMessageId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, event.messageId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, event.sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, event.siteId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, event.areaId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 7, event.eventType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 8, event.severity.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (event.rawCode.isEmpty()) sqlite3_bind_null(stmt, 9);
    else sqlite3_bind_text(stmt, 9, event.rawCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (event.sourceEventId.isEmpty()) sqlite3_bind_null(stmt, 10);
    else sqlite3_bind_text(stmt, 10, event.sourceEventId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 11, event.sourceOccurredAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 12, event.receivedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 13, event.effectiveEventTime.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 14, event.dedupKey.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 15, event.valueHash.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 16, event.payloadJson.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 17, event.createdAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc == SQLITE_DONE) {
        inserted = true;
        return true;
    }
    if (rc == SQLITE_CONSTRAINT) {
        if (!prep(db, "SELECT value_hash FROM standard_event_v3 WHERE dedup_key=?", &stmt)) {
            telemetryErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("event storage is unavailable"), true);
            return false;
        }
        sqlite3_bind_text(stmt, 1, event.dedupKey.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool found = sqlite3_step(stmt) == SQLITE_ROW;
        const QString existingHash = found ? colText(stmt, 0) : QString();
        sqlite3_finalize(stmt);
        if (found && existingHash == event.valueHash) {
            inserted = false;
            return true;
        }
        telemetryErr(e, QStringLiteral("CONFLICT"), QStringLiteral("standard event conflict"));
        return false;
    }
    telemetryErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("event storage is unavailable"), true);
    return false;
}

bool updateStandardEventsProcessed(sqlite3* db, const QString& ingressMessageId) {
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, "UPDATE standard_event_v3 SET processing_status='PROCESSED' WHERE ingress_message_id=?", &stmt))
        return false;
    sqlite3_bind_text(stmt, 1, ingressMessageId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

struct NormalizedCounts {
    int samplesInserted = 0;
    int eventsInserted = 0;
};

bool normalizeTelemetryPayload(sqlite3* db, const IngressRow& row, const QJsonObject& envelope,
                               const SourceRuntime& source, NormalizedCounts& counts, ProjectError& e,
                               bool& retryableFailure) {
    const QJsonObject payload = envelope.value(QStringLiteral("payload")).toObject();
    const QJsonArray points = payload.value(QStringLiteral("points")).toArray();
    if (points.isEmpty() || points.size() > 100) {
        telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("points must contain 1 to 100 items"));
        return false;
    }
    const QString sampleIdValue = payload.value(QStringLiteral("sampleId")).isString()
        ? payload.value(QStringLiteral("sampleId")).toString() : QString();
    if (!sampleIdValue.isEmpty() && points.size() != 1) {
        telemetryErr(e, QStringLiteral("VALIDATION_FAILED"),
                     QStringLiteral("sampleId is only valid for a single-point telemetry message"));
        return false;
    }
    if (!sampleIdValue.isEmpty() && !safeId(sampleIdValue)) {
        telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sampleId is invalid"));
        return false;
    }
    QSet<QString> seenCodes;
    const QString createdAt = isoString(QDateTime::currentDateTimeUtc());
    for (const QJsonValue& value : points) {
        if (!value.isObject()) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("telemetry point must be an object"));
            return false;
        }
        const QJsonObject item = value.toObject();
        static const QSet<QString> allowed{
            QStringLiteral("code"), QStringLiteral("value"), QStringLiteral("unit"), QStringLiteral("quality")
        };
        for (auto it = item.begin(); it != item.end(); ++it) {
            if (!allowed.contains(it.key())) {
                telemetryErr(e, QStringLiteral("BAD_REQUEST"),
                             QStringLiteral("telemetry point contains an unsupported field"));
                return false;
            }
        }
        const QString code = item.value(QStringLiteral("code")).toString();
        if (!safePointCode(code) || seenCodes.contains(code) || !manifestDeclaresPoint(source.manifest, code)) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"),
                         QStringLiteral("telemetry point code is invalid or not declared"));
            return false;
        }
        seenCodes.insert(code);
        PointDefinition definition;
        if (!loadPointDefinition(db, row.sourceId, code, definition)) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"),
                         QStringLiteral("telemetry point definition is missing"));
            return false;
        }
        const QString quality = item.value(QStringLiteral("quality")).toString(QStringLiteral("GOOD"));
        ScalarValue scalar;
        if (!validateScalar(definition, item.value(QStringLiteral("value")),
                            item.value(QStringLiteral("unit")), quality, scalar, e)) {
            return false;
        }
        SampleInput sample;
        sample.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        sample.sampleId = points.size() == 1 ? sampleIdValue : QString();
        sample.sourceId = row.sourceId;
        sample.sourcePointId = definition.id;
        sample.pointCode = code;
        sample.siteId = row.siteId;
        sample.areaId = row.areaId;
        sample.observedAt = row.observedAt;
        sample.receivedAt = row.receivedAt;
        sample.scalar = scalar;
        sample.hasSequence = row.hasSequence;
        sample.sequence = row.sequence;
        sample.messageId = row.messageId;
        sample.ingressMessageId = row.id;
        sample.createdAt = createdAt;
        ExistingSample existing;
        const SampleOutcome outcome = insertNormalizedSample(db, sample, existing);
        if (outcome == SampleOutcome::Conflict) {
            telemetryErr(e, QStringLiteral("CONFLICT"), QStringLiteral("telemetry sample conflict"));
            return false;
        }
        if (outcome == SampleOutcome::Error) {
            telemetryErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("telemetry storage is unavailable"), true);
            retryableFailure = true;
            return false;
        }
        if (outcome == SampleOutcome::Inserted) ++counts.samplesInserted;
    }
    return true;
}

bool normalizeEventPayload(sqlite3* db, const IngressRow& row, const QJsonObject& envelope,
                           const SourceRuntime& source, NormalizedCounts& counts, ProjectError& e,
                           bool& retryableFailure) {
    const QJsonObject payload = envelope.value(QStringLiteral("payload")).toObject();
    static const QSet<QString> allowed{
        QStringLiteral("eventType"), QStringLiteral("severity"), QStringLiteral("sourceEventId"),
        QStringLiteral("rawCode"), QStringLiteral("attributes")
    };
    for (auto it = payload.begin(); it != payload.end(); ++it) {
        if (!allowed.contains(it.key())) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("event payload contains an unsupported field"));
            return false;
        }
    }
    const QString eventType = payload.value(QStringLiteral("eventType")).toString();
    const auto mappings = eventMappingsFromManifest(source.manifest);
    if (!safeId(eventType) || !mappings.contains(eventType)) {
        telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("eventType is not declared"));
        return false;
    }
    const QJsonObject mapping = mappings.value(eventType);
    const QString defaultSeverity = mapping.value(QStringLiteral("defaultSeverity")).toString();
    const QString severity = payload.contains(QStringLiteral("severity"))
        ? payload.value(QStringLiteral("severity")).toString() : defaultSeverity;
    static const QSet<QString> severities{
        QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high"), QStringLiteral("critical")
    };
    if (!severities.contains(severity)) {
        telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("event severity is invalid"));
        return false;
    }
    QString rawCode;
    QString sourceEventId;
    for (const QString& field : {QStringLiteral("sourceEventId"), QStringLiteral("rawCode")}) {
        if (payload.contains(field) && !payload.value(field).isNull()) {
            if (!payload.value(field).isString() || !safeId(payload.value(field).toString())) {
                telemetryErr(e, QStringLiteral("BAD_REQUEST"), field + QStringLiteral(" is invalid"));
                return false;
            }
            if (field == QStringLiteral("sourceEventId")) sourceEventId = payload.value(field).toString();
            else rawCode = payload.value(field).toString();
        }
    }
    QJsonObject normalizedAttributes;
    if (payload.contains(QStringLiteral("attributes"))) {
        if (!payload.value(QStringLiteral("attributes")).isObject()) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("event attributes must be an object"));
            return false;
        }
        const QJsonObject attributes = payload.value(QStringLiteral("attributes")).toObject();
        const QJsonObject schema = mapping.value(QStringLiteral("attributes")).toObject();
        if (!validateEventAttributes(attributes, schema)) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("event attributes are invalid"));
            return false;
        }
        for (auto it = attributes.begin(); it != attributes.end(); ++it) {
            if (schema.contains(it.key())) normalizedAttributes.insert(it.key(), it.value());
        }
    }
    const QByteArray payloadBytes = QJsonDocument(normalizedAttributes).toJson(QJsonDocument::Compact);
    if (payloadBytes.size() > 16384) {
        telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("event attributes are too large"));
        return false;
    }
    QJsonObject hashInput{
        {QStringLiteral("sourceId"), row.sourceId},
        {QStringLiteral("siteId"), row.siteId},
        {QStringLiteral("areaId"), row.areaId},
        {QStringLiteral("eventType"), eventType},
        {QStringLiteral("severity"), severity},
        {QStringLiteral("rawCode"), rawCode.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(rawCode)},
        {QStringLiteral("sourceEventId"), sourceEventId.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(sourceEventId)},
        {QStringLiteral("observedAt"), row.observedAt},
        {QStringLiteral("attributes"), normalizedAttributes}
    };
    const QString valueHash = fgSha256Hex(QJsonDocument(hashInput).toJson(QJsonDocument::Compact));
    EventInput event;
    event.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    event.ingressMessageId = row.id;
    event.messageId = row.messageId;
    event.sourceId = row.sourceId;
    event.siteId = row.siteId;
    event.areaId = row.areaId;
    event.eventType = eventType;
    event.severity = severity;
    event.rawCode = rawCode;
    event.sourceEventId = sourceEventId;
    event.sourceOccurredAt = row.observedAt;
    event.receivedAt = row.receivedAt;
    event.effectiveEventTime = row.observedAt;
    event.valueHash = valueHash;
    event.payloadJson = QString::fromUtf8(payloadBytes);
    event.createdAt = isoString(QDateTime::currentDateTimeUtc());
    event.dedupKey = sourceEventId.isEmpty()
        ? QStringLiteral("event-hash:") + row.sourceId + QStringLiteral(":") + valueHash
        : QStringLiteral("event:") + row.sourceId + QStringLiteral(":") + sourceEventId;
    bool inserted = false;
    if (!insertStandardEvent(db, event, inserted, e)) {
        retryableFailure = e.retryable;
        return false;
    }
    if (inserted) ++counts.eventsInserted;
    return true;
}

bool validateHeartbeatPayload(const QJsonObject& payload, ProjectError& e) {
    static const QSet<QString> allowed{
        QStringLiteral("status"), QStringLiteral("firmwareVersion"),
        QStringLiteral("battery"), QStringLiteral("signalQuality")
    };
    for (auto it = payload.begin(); it != payload.end(); ++it) {
        if (!allowed.contains(it.key())) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("heartbeat/status payload contains an unsupported field"));
            return false;
        }
    }
    if (payload.contains(QStringLiteral("status"))) {
        const QString status = payload.value(QStringLiteral("status")).toString();
        if (!payload.value(QStringLiteral("status")).isString()
            || !QSet<QString>{QStringLiteral("ONLINE"), QStringLiteral("OFFLINE"), QStringLiteral("DEGRADED")}.contains(status)) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("device status is invalid"));
            return false;
        }
    }
    if (payload.contains(QStringLiteral("firmwareVersion"))) {
        if (!payload.value(QStringLiteral("firmwareVersion")).isString()
            || payload.value(QStringLiteral("firmwareVersion")).toString().size() > 64) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("firmwareVersion is invalid"));
            return false;
        }
    }
    if (payload.contains(QStringLiteral("battery"))) {
        double battery = 0;
        if (!finiteDouble(payload.value(QStringLiteral("battery")), battery) || battery < 0 || battery > 100) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("battery is invalid"));
            return false;
        }
    }
    if (payload.contains(QStringLiteral("signalQuality"))) {
        double signal = 0;
        if (!finiteDouble(payload.value(QStringLiteral("signalQuality")), signal)) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("signalQuality is invalid"));
            return false;
        }
    }
    return true;
}

bool encodeCursor(const QJsonObject& payload, QString& cursor, ProjectError& e) {
    const QByteArray protectedBytes = fgTicketProtect(QJsonDocument(payload).toJson(QJsonDocument::Compact));
    if (protectedBytes.isEmpty()) {
        telemetryErr(e, QStringLiteral("INTERNAL"), QStringLiteral("pagination cursor could not be created"));
        return false;
    }
    cursor = QString::fromLatin1(protectedBytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
    return true;
}

bool decodeCursor(const QString& cursor, QJsonObject& payload, ProjectError& e) {
    const QByteArray encoded = cursor.toLatin1();
    const QByteArray bytes = QByteArray::fromBase64(encoded, QByteArray::Base64UrlEncoding);
    if (bytes.isEmpty()) {
        telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("cursor is invalid"));
        return false;
    }
    const QByteArray plain = fgTicketUnprotect(bytes);
    if (plain.isEmpty()) {
        telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("cursor is invalid"));
        return false;
    }
    const QJsonDocument document = QJsonDocument::fromJson(plain);
    if (!document.isObject()) {
        telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("cursor is invalid"));
        return false;
    }
    payload = document.object();
    QDateTime expiry;
    if (payload.value(QStringLiteral("kind")).toString() != QStringLiteral("telemetry.cursor")
        || !parseUtcTimestamp(payload.value(QStringLiteral("expiresAt")).toString(), expiry)
        || expiry <= QDateTime::currentDateTimeUtc()) {
        telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("cursor is invalid or expired"));
        return false;
    }
    return true;
}

QString appendPlaceholders(QStringList& bindings, const QStringList& values) {
    QStringList placeholders;
    for (const QString& value : values) {
        placeholders.append(QStringLiteral("?"));
        bindings.append(value);
    }
    return placeholders.join(',');
}

QString filtersFingerprint(const QString& mode, bool allSites, const QStringList& sites,
                           const QStringList& sources, const QStringList& points,
                           const QString& quality, const QString& from, const QString& to) {
    QJsonObject object{
        {QStringLiteral("mode"), mode},
        {QStringLiteral("allSites"), allSites},
        {QStringLiteral("sites"), QJsonArray::fromStringList(sites)},
        {QStringLiteral("sources"), QJsonArray::fromStringList(sources)},
        {QStringLiteral("points"), QJsonArray::fromStringList(points)},
        {QStringLiteral("quality"), quality},
        {QStringLiteral("from"), from},
        {QStringLiteral("to"), to}
    };
    return fgSha256Hex(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

struct TelemetryScope {
    bool allSites = false;
    QStringList sites;
    QStringList sources;
    QStringList pointCodes;
};

QString scopeWhere(const TelemetryScope& scope, QStringList& bindings, bool includeCursor = false) {
    Q_UNUSED(includeCursor);
    QStringList conditions;
    if (!scope.allSites) {
        if (scope.sites.isEmpty()) return QStringLiteral("0");
        conditions.append(QStringLiteral("site_id IN (%1)").arg(appendPlaceholders(bindings, scope.sites)));
    }
    if (!scope.sources.isEmpty()) {
        conditions.append(QStringLiteral("source_id IN (%1)").arg(appendPlaceholders(bindings, scope.sources)));
    }
    if (!scope.pointCodes.isEmpty()) {
        conditions.append(QStringLiteral("point_code IN (%1)").arg(appendPlaceholders(bindings, scope.pointCodes)));
    }
    return conditions.isEmpty() ? QStringLiteral("1=1") : conditions.join(QStringLiteral(" AND "));
}

void bindStringList(sqlite3_stmt* stmt, int& index, const QStringList& values) {
    for (const QString& value : values) {
        sqlite3_bind_text(stmt, index++, value.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    }
}

bool bindScopeFilters(sqlite3_stmt* stmt, int& index, const TelemetryScope& scope) {
    if (!scope.allSites) {
        if (scope.sites.isEmpty()) return false;
        bindStringList(stmt, index, scope.sites);
    }
    bindStringList(stmt, index, scope.sources);
    bindStringList(stmt, index, scope.pointCodes);
    return true;
}

QJsonObject querySamples(sqlite3* db, const TelemetryScope& scope, const QJsonObject& p,
                         ProjectError& e) {
    const QString requestedMode = p.value(QStringLiteral("mode")).toString();
    QString mode = requestedMode;
    if (mode.isEmpty()) mode = (p.contains(QStringLiteral("from")) || p.contains(QStringLiteral("to")))
        ? QStringLiteral("range") : QStringLiteral("recent");
    if (mode != QStringLiteral("latest") && mode != QStringLiteral("recent") && mode != QStringLiteral("range")) {
        telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("mode is invalid"));
        return {};
    }
    qint64 limit = kDefaultSampleQueryLimit;
    if (!integerParam(p, QStringLiteral("limit"), kDefaultSampleQueryLimit, 1,
                      kMaxSampleQueryLimit, limit, e)) return {};
    QString quality = p.value(QStringLiteral("quality")).toString();
    if (!quality.isEmpty() && quality != QStringLiteral("GOOD") && quality != QStringLiteral("UNCERTAIN")
        && quality != QStringLiteral("BAD")) {
        telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("quality is invalid"));
        return {};
    }
    QDateTime from;
    QDateTime to;
    const bool hasFrom = p.contains(QStringLiteral("from"));
    const bool hasTo = p.contains(QStringLiteral("to"));
    if (hasFrom && !parseUtcTimestamp(p.value(QStringLiteral("from")).toString(), from)) {
        telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("from must be UTC ISO 8601"));
        return {};
    }
    if (hasTo && !parseUtcTimestamp(p.value(QStringLiteral("to")).toString(), to)) {
        telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("to must be UTC ISO 8601"));
        return {};
    }
    if (mode == QStringLiteral("range") && (!hasFrom || !hasTo)) {
        telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("range mode requires from and to"));
        return {};
    }
    if (hasFrom && hasTo && (from > to || from.secsTo(to) > kMaxQueryRangeSeconds)) {
        telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("time range is invalid or too large"));
        return {};
    }

    const QString fingerprint = filtersFingerprint(mode, scope.allSites, scope.sites, scope.sources,
                                                  scope.pointCodes, quality,
                                                  hasFrom ? isoString(from) : QString(),
                                                  hasTo ? isoString(to) : QString());
    QString cursorObservedAt;
    QString cursorId;
    if (p.contains(QStringLiteral("cursor")) && !p.value(QStringLiteral("cursor")).isNull()) {
        if (mode == QStringLiteral("latest")) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("cursor is not supported in latest mode"));
            return {};
        }
        QJsonObject cursor;
        if (!decodeCursor(p.value(QStringLiteral("cursor")).toString(), cursor, e)) return {};
        if (cursor.value(QStringLiteral("fingerprint")).toString() != fingerprint) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("cursor does not match query"));
            return {};
        }
        cursorObservedAt = cursor.value(QStringLiteral("observedAt")).toString();
        cursorId = cursor.value(QStringLiteral("id")).toString();
        QDateTime cursorTime;
        if (!safeId(cursorId) || !parseUtcTimestamp(cursorObservedAt, cursorTime)) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("cursor is invalid"));
            return {};
        }
    }

    QString sql;
    QStringList bindings;
    if (mode == QStringLiteral("latest")) {
        QStringList innerConditions{scopeWhere(scope, bindings)};
        if (!quality.isEmpty()) innerConditions.append(QStringLiteral("quality=?"));
        if (hasFrom) innerConditions.append(QStringLiteral("observed_at>=?"));
        if (hasTo) innerConditions.append(QStringLiteral("observed_at<=?"));
        sql = QStringLiteral(
            "SELECT %1 FROM telemetry_sample t WHERE t.id IN ("
            "SELECT id FROM (SELECT id,ROW_NUMBER() OVER (PARTITION BY source_id,point_code "
            "ORDER BY observed_at DESC,created_at DESC,id DESC) AS rn FROM telemetry_sample WHERE %2) WHERE rn=1)"
            " ORDER BY t.source_id,t.point_code LIMIT ?")
                  .arg(QString::fromLatin1(kSampleColumns), innerConditions.join(QStringLiteral(" AND ")));
    } else {
        QStringList conditions{scopeWhere(scope, bindings)};
        if (!quality.isEmpty()) conditions.append(QStringLiteral("quality=?"));
        if (hasFrom) conditions.append(QStringLiteral("observed_at>=?"));
        if (hasTo) conditions.append(QStringLiteral("observed_at<=?"));
        if (!cursorObservedAt.isEmpty()) {
            conditions.append(QStringLiteral("(observed_at<? OR (observed_at=? AND id<?))"));
        }
        sql = QStringLiteral("SELECT %1 FROM telemetry_sample WHERE %2 ORDER BY observed_at DESC,id DESC LIMIT ?")
                  .arg(QString::fromLatin1(kSampleColumns), conditions.join(QStringLiteral(" AND ")));
    }

    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, sql, &stmt)) {
        telemetryErr(e, QStringLiteral("INTERNAL"), QStringLiteral("telemetry query failed"));
        return {};
    }
    int index = 1;
    if (mode == QStringLiteral("latest")) {
        bindScopeFilters(stmt, index, scope);
        if (!quality.isEmpty()) sqlite3_bind_text(stmt, index++, quality.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (hasFrom) sqlite3_bind_text(stmt, index++, isoString(from).toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (hasTo) sqlite3_bind_text(stmt, index++, isoString(to).toUtf8().constData(), -1, SQLITE_TRANSIENT);
    } else {
        bindScopeFilters(stmt, index, scope);
        if (!quality.isEmpty()) sqlite3_bind_text(stmt, index++, quality.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (hasFrom) sqlite3_bind_text(stmt, index++, isoString(from).toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (hasTo) sqlite3_bind_text(stmt, index++, isoString(to).toUtf8().constData(), -1, SQLITE_TRANSIENT);
        if (!cursorObservedAt.isEmpty()) {
            sqlite3_bind_text(stmt, index++, cursorObservedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, index++, cursorObservedAt.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, index++, cursorId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        }
    }
    sqlite3_bind_int64(stmt, index, limit + 1);
    QJsonArray samples;
    QString lastObservedAt;
    QString lastId;
    bool truncated = false;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (samples.size() >= limit) {
            truncated = true;
            break;
        }
        const QJsonObject object = sampleJson(stmt);
        samples.append(object);
        lastObservedAt = object.value(QStringLiteral("observedAt")).toString();
        lastId = object.value(QStringLiteral("id")).toString();
    }
    sqlite3_finalize(stmt);

    QJsonValue nextCursor(QJsonValue::Null);
    if (truncated && mode != QStringLiteral("latest") && !lastId.isEmpty()) {
        QJsonObject cursorPayload{
            {QStringLiteral("kind"), QStringLiteral("telemetry.cursor")},
            {QStringLiteral("fingerprint"), fingerprint},
            {QStringLiteral("observedAt"), lastObservedAt},
            {QStringLiteral("id"), lastId},
            {QStringLiteral("expiresAt"), isoString(QDateTime::currentDateTimeUtc().addSecs(kCursorLifetimeSeconds))}
        };
        QString encoded;
        if (!encodeCursor(cursorPayload, encoded, e)) return {};
        nextCursor = encoded;
    }
    QJsonObject response{
        {QStringLiteral("mode"), mode},
        {QStringLiteral("samples"), samples},
        {QStringLiteral("count"), samples.size()},
        {QStringLiteral("truncated"), truncated},
        {QStringLiteral("nextCursor"), nextCursor}
    };
    if (hasFrom) response.insert(QStringLiteral("windowStart"), isoString(from));
    if (hasTo) response.insert(QStringLiteral("windowEnd"), isoString(to));
    return response;
}

struct SampleRow {
    QJsonObject json;
    QString id;
    QString valueType;
    double numeric = 0;
    bool hasNumeric = false;
    QString quality;
    qint64 sequence = 0;
    bool hasSequence = false;
    QDateTime observed;
};

QJsonValue samplePrimaryValue(const QJsonObject& sample) {
    const QString type = sample.value(QStringLiteral("valueType")).toString();
    if (type == QStringLiteral("number") || type == QStringLiteral("integer")) {
        return sample.value(QStringLiteral("numericValue"));
    }
    if (type == QStringLiteral("boolean")) return sample.value(QStringLiteral("booleanValue"));
    return sample.value(QStringLiteral("textValue"));
}

double linearSlopePerMinute(const QVector<QPair<double, double>>& points) {
    if (points.size() < 2) return std::numeric_limits<double>::quiet_NaN();
    double sumX = 0, sumY = 0;
    for (const auto& point : points) {
        sumX += point.first;
        sumY += point.second;
    }
    const double n = static_cast<double>(points.size());
    const double meanX = sumX / n;
    const double meanY = sumY / n;
    double covariance = 0;
    double variance = 0;
    for (const auto& point : points) {
        const double dx = point.first - meanX;
        covariance += dx * (point.second - meanY);
        variance += dx * dx;
    }
    if (variance <= 0) return std::numeric_limits<double>::quiet_NaN();
    return covariance / variance;
}

QJsonObject summarizeSeries(sqlite3* db, const QString& sourceId, const QString& pointCode,
                            const QDateTime& from, const QDateTime& to, qint64 bucketSeconds,
                            qint64 expectedIntervalSeconds, qint64 sequenceGapThreshold,
                            bool hasThreshold, double threshold, ProjectError& e) {
    const QString fromIso = isoString(from);
    const QString toIso = isoString(to);
    sqlite3_stmt* stmt = nullptr;
    const QString sql = QStringLiteral("SELECT %1 FROM telemetry_sample WHERE source_id=? AND point_code=? "
                                       "AND observed_at>=? AND observed_at<=? ORDER BY observed_at ASC,id ASC LIMIT ?")
                            .arg(QString::fromLatin1(kSampleColumns));
    if (!prep(db, sql, &stmt)) {
        telemetryErr(e, QStringLiteral("INTERNAL"), QStringLiteral("telemetry summary query failed"));
        return {};
    }
    sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, pointCode.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, fromIso.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, toIso.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 5, kMaxSummaryRowsPerSeries + 1);
    QVector<SampleRow> rows;
    bool truncated = false;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (rows.size() >= kMaxSummaryRowsPerSeries) {
            truncated = true;
            break;
        }
        const QJsonObject json = sampleJson(stmt);
        SampleRow row;
        row.json = json;
        row.id = json.value(QStringLiteral("id")).toString();
        row.valueType = json.value(QStringLiteral("valueType")).toString();
        row.quality = json.value(QStringLiteral("quality")).toString();
        row.hasNumeric = row.valueType == QStringLiteral("number") || row.valueType == QStringLiteral("integer");
        if (row.hasNumeric) row.numeric = json.value(QStringLiteral("numericValue")).toDouble();
        row.hasSequence = json.value(QStringLiteral("sequence")).isDouble();
        if (row.hasSequence) row.sequence = json.value(QStringLiteral("sequence")).toInteger();
        row.observed = QDateTime::fromString(json.value(QStringLiteral("observedAt")).toString(), Qt::ISODateWithMs).toUTC();
        rows.append(row);
    }
    sqlite3_finalize(stmt);

    PointDefinition definition;
    const bool hasDefinition = loadPointDefinition(db, sourceId, pointCode, definition);
    if (!hasDefinition) {
        telemetryErr(e, QStringLiteral("INTERNAL"), QStringLiteral("telemetry point definition is missing"));
        return {};
    }
    QJsonObject qualityCounts{
        {QStringLiteral("GOOD"), 0}, {QStringLiteral("UNCERTAIN"), 0}, {QStringLiteral("BAD"), 0}
    };
    int goodCount = 0;
    QVector<SampleRow> goodRows;
    for (const SampleRow& row : rows) {
        if (qualityCounts.contains(row.quality)) {
            qualityCounts[row.quality] = qualityCounts.value(row.quality).toInt() + 1;
        }
        if (row.quality == QStringLiteral("GOOD")) {
            ++goodCount;
            goodRows.append(row);
        }
    }
    const double qualityTotal = static_cast<double>(rows.size());
    QJsonObject qualityRatios{
        {QStringLiteral("GOOD"), qualityTotal > 0 ? static_cast<double>(qualityCounts.value(QStringLiteral("GOOD")).toInt()) / qualityTotal : 0.0},
        {QStringLiteral("UNCERTAIN"), qualityTotal > 0 ? static_cast<double>(qualityCounts.value(QStringLiteral("UNCERTAIN")).toInt()) / qualityTotal : 0.0},
        {QStringLiteral("BAD"), qualityTotal > 0 ? static_cast<double>(qualityCounts.value(QStringLiteral("BAD")).toInt()) / qualityTotal : 0.0}
    };

    QJsonValue latest(QJsonValue::Null);
    QJsonValue first(QJsonValue::Null);
    QJsonValue last(QJsonValue::Null);
    QJsonValue minimum(QJsonValue::Null);
    QJsonValue maximum(QJsonValue::Null);
    QJsonValue average(QJsonValue::Null);
    QJsonValue trend(QJsonValue::Null);
    QJsonValue breached(QJsonValue::Null);
    if (!rows.isEmpty()) latest = samplePrimaryValue(rows.last().json);
    if (!goodRows.isEmpty()) {
        first = samplePrimaryValue(goodRows.first().json);
        last = samplePrimaryValue(goodRows.last().json);
    }
    bool numericStats = !rows.isEmpty() && rows.first().hasNumeric;
    if (numericStats && !goodRows.isEmpty()) {
        double minValue = goodRows.first().numeric;
        double maxValue = minValue;
        double sum = 0;
        QVector<QPair<double, double>> slopePoints;
        for (const SampleRow& row : goodRows) {
            minValue = std::min(minValue, row.numeric);
            maxValue = std::max(maxValue, row.numeric);
            sum += row.numeric;
            slopePoints.append({static_cast<double>(row.observed.toMSecsSinceEpoch()) / 60000.0, row.numeric});
        }
        minimum = QJsonValue(minValue);
        maximum = QJsonValue(maxValue);
        average = QJsonValue(sum / static_cast<double>(goodRows.size()));
        const double slope = linearSlopePerMinute(slopePoints);
        if (std::isfinite(slope)) trend = QJsonValue(slope);
        if (hasThreshold) {
            double seconds = 0;
            for (qsizetype index = 0; index + 1 < goodRows.size(); ++index) {
                if (goodRows.at(index).numeric >= threshold) {
                    const double delta = static_cast<double>(goodRows.at(index).observed.msecsTo(goodRows.at(index + 1).observed)) / 1000.0;
                    if (delta > 0) seconds += delta;
                }
            }
            breached = QJsonValue(seconds);
        }
    }

    QVector<qint64> sequences;
    qint64 outOfOrder = 0;
    bool hasPreviousSequence = false;
    qint64 previousSequence = 0;
    for (const SampleRow& row : rows) {
        if (!row.hasSequence) continue;
        sequences.append(row.sequence);
        if (hasPreviousSequence && row.sequence < previousSequence) ++outOfOrder;
        previousSequence = row.sequence;
        hasPreviousSequence = true;
    }
    std::sort(sequences.begin(), sequences.end());
    qint64 gapCount = 0;
    qint64 largestGap = 0;
    qint64 duplicateSequenceCount = 0;
    for (qsizetype index = 1; index < sequences.size(); ++index) {
        const qint64 delta = sequences.at(index) - sequences.at(index - 1);
        if (delta == 0) {
            ++duplicateSequenceCount;
        } else if (delta > sequenceGapThreshold) {
            ++gapCount;
            largestGap = std::max(largestGap, delta - sequenceGapThreshold);
        }
    }

    QJsonArray missingIntervals;
    qint64 missingIntervalCount = 0;
    if (expectedIntervalSeconds > 0) {
        auto addMissing = [&](const QDateTime& start, const QDateTime& end) {
            const qint64 gap = start.msecsTo(end) / 1000;
            if (gap <= expectedIntervalSeconds) return;
            ++missingIntervalCount;
            if (missingIntervals.size() < 100) {
                missingIntervals.append(QJsonObject{
                    {QStringLiteral("from"), isoString(start)},
                    {QStringLiteral("to"), isoString(end)},
                    {QStringLiteral("durationSeconds"), static_cast<double>(gap)}
                });
            }
        };
        if (rows.isEmpty()) {
            addMissing(from, to);
        } else {
            addMissing(from, rows.first().observed);
            for (qsizetype index = 0; index + 1 < rows.size(); ++index) {
                addMissing(rows.at(index).observed, rows.at(index + 1).observed);
            }
            addMissing(rows.last().observed, to);
        }
    }

    QString coverage = QStringLiteral("COMPLETE");
    QString coverageReason;
    if (rows.isEmpty()) {
        coverage = QStringLiteral("MISSING");
        coverageReason = QStringLiteral("NO_SAMPLES");
    } else if (truncated) {
        coverage = QStringLiteral("PARTIAL");
        coverageReason = QStringLiteral("TRUNCATED");
    } else if (expectedIntervalSeconds <= 0) {
        coverage = QStringLiteral("PARTIAL");
        coverageReason = QStringLiteral("NO_EXPECTED_INTERVAL");
    } else if (missingIntervalCount > 0) {
        coverage = QStringLiteral("PARTIAL");
        coverageReason = QStringLiteral("MISSING_INTERVALS");
    } else if (goodCount == 0) {
        coverage = QStringLiteral("PARTIAL");
        coverageReason = QStringLiteral("NO_GOOD_SAMPLES");
    }

    QJsonArray buckets;
    if (bucketSeconds > 0 && !rows.isEmpty()) {
        const qint64 fromSeconds = from.toSecsSinceEpoch();
        const qint64 bucketCount = (to.toSecsSinceEpoch() - fromSeconds) / bucketSeconds + 2;
        if (bucketCount > kMaxSummaryBuckets + 1) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("bucket count is too large"));
            return {};
        }
        struct Bucket {
            QDateTime start;
            QDateTime end;
            QVector<SampleRow> rows;
        };
        QMap<qint64, Bucket> bucketMap;
        for (const SampleRow& row : rows) {
            const qint64 key = row.observed.toSecsSinceEpoch() / bucketSeconds;
            if (!bucketMap.contains(key)) {
                Bucket bucket;
                bucket.start = QDateTime::fromSecsSinceEpoch(key * bucketSeconds, QTimeZone::UTC);
                bucket.end = QDateTime::fromSecsSinceEpoch((key + 1) * bucketSeconds, QTimeZone::UTC);
                bucketMap.insert(key, bucket);
            }
            bucketMap[key].rows.append(row);
        }
        for (auto it = bucketMap.cbegin(); it != bucketMap.cend(); ++it) {
            const Bucket& bucket = it.value();
            QJsonObject object{
                {QStringLiteral("bucketStart"), isoString(bucket.start)},
                {QStringLiteral("bucketEnd"), isoString(bucket.end)},
                {QStringLiteral("sampleCount"), bucket.rows.size()}
            };
            QJsonValue bMin(QJsonValue::Null), bMax(QJsonValue::Null), bAvg(QJsonValue::Null);
            QJsonValue bFirst = samplePrimaryValue(bucket.rows.first().json);
            QJsonValue bLast = samplePrimaryValue(bucket.rows.last().json);
            if (bucket.rows.first().hasNumeric) {
                double minValue = bucket.rows.first().numeric;
                double maxValue = minValue;
                double sum = 0;
                for (const SampleRow& row : bucket.rows) {
                    minValue = std::min(minValue, row.numeric);
                    maxValue = std::max(maxValue, row.numeric);
                    sum += row.numeric;
                }
                bMin = QJsonValue(minValue);
                bMax = QJsonValue(maxValue);
                bAvg = QJsonValue(sum / static_cast<double>(bucket.rows.size()));
            }
            object.insert(QStringLiteral("min"), bMin);
            object.insert(QStringLiteral("max"), bMax);
            object.insert(QStringLiteral("average"), bAvg);
            object.insert(QStringLiteral("first"), bFirst);
            object.insert(QStringLiteral("last"), bLast);
            QJsonObject bq{{QStringLiteral("GOOD"), 0}, {QStringLiteral("UNCERTAIN"), 0}, {QStringLiteral("BAD"), 0}};
            for (const SampleRow& row : bucket.rows) {
                if (bq.contains(row.quality)) bq[row.quality] = bq.value(row.quality).toInt() + 1;
            }
            object.insert(QStringLiteral("quality"), bq);
            buckets.append(object);
        }
    }

    QJsonObject summary{
        {QStringLiteral("sourceId"), sourceId},
        {QStringLiteral("pointCode"), pointCode},
        {QStringLiteral("unit"), definition.unit.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(definition.unit)},
        {QStringLiteral("valueType"), definition.dataType.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(definition.dataType)},
        {QStringLiteral("windowStart"), fromIso},
        {QStringLiteral("windowEnd"), toIso},
        {QStringLiteral("latest"), latest},
        {QStringLiteral("min"), minimum},
        {QStringLiteral("max"), maximum},
        {QStringLiteral("average"), average},
        {QStringLiteral("first"), first},
        {QStringLiteral("last"), last},
        {QStringLiteral("sampleCount"), rows.size()},
        {QStringLiteral("goodSampleCount"), goodCount},
        {QStringLiteral("trendPerMinute"), trend},
        {QStringLiteral("threshold"), hasThreshold ? QJsonValue(threshold) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("breachedDurationSeconds"), breached},
        {QStringLiteral("quality"), qualityCounts},
        {QStringLiteral("qualityRatios"), qualityRatios},
        {QStringLiteral("sequenceGap"), QJsonObject{
             {QStringLiteral("gapCount"), static_cast<double>(gapCount)},
             {QStringLiteral("largestGap"), static_cast<double>(largestGap)},
             {QStringLiteral("duplicateSequenceCount"), static_cast<double>(duplicateSequenceCount)},
             {QStringLiteral("outOfOrderCount"), static_cast<double>(outOfOrder)}
         }},
        {QStringLiteral("expectedIntervalSeconds"), expectedIntervalSeconds > 0 ? QJsonValue(static_cast<double>(expectedIntervalSeconds)) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("missingIntervalCount"), static_cast<double>(missingIntervalCount)},
        {QStringLiteral("missingIntervals"), missingIntervals},
        {QStringLiteral("coverage"), coverage},
        {QStringLiteral("coverageReason"), coverageReason.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(coverageReason)},
        {QStringLiteral("truncated"), truncated}
    };
    if (bucketSeconds > 0) {
        summary.insert(QStringLiteral("bucketSeconds"), static_cast<double>(bucketSeconds));
        summary.insert(QStringLiteral("buckets"), buckets);
    }
    const QString summaryHash = fgSha256Hex(QJsonDocument(summary).toJson(QJsonDocument::Compact));
    summary.insert(QStringLiteral("summaryHash"), summaryHash);
    summary.insert(QStringLiteral("factId"),
                   QStringLiteral("telemetry:%1:%2:%3:%4:%5")
                       .arg(sourceId, pointCode, fromIso, toIso, summaryHash.left(12)));
    return summary;
}

bool resolveSeries(sqlite3* db, const TelemetryScope& scope, QVector<QPair<QString, QString>>& series,
                   ProjectError& e) {
    if (!scope.allSites && scope.sites.isEmpty()) return true;
    QStringList bindings;
    QStringList conditions;
    if (!scope.allSites) {
        conditions.append(QStringLiteral("s.site_id IN (%1)").arg(appendPlaceholders(bindings, scope.sites)));
    }
    if (!scope.sources.isEmpty()) {
        conditions.append(QStringLiteral("sp.source_id IN (%1)").arg(appendPlaceholders(bindings, scope.sources)));
    }
    if (!scope.pointCodes.isEmpty()) {
        conditions.append(QStringLiteral("sp.code IN (%1)").arg(appendPlaceholders(bindings, scope.pointCodes)));
    }
    const QString where = conditions.isEmpty() ? QStringLiteral("1=1") : conditions.join(QStringLiteral(" AND "));
    const QString sql = QStringLiteral(
        "SELECT sp.source_id,sp.code FROM source_point sp JOIN source s ON s.id=sp.source_id "
        "WHERE %1 ORDER BY sp.source_id,sp.code LIMIT ?").arg(where);
    sqlite3_stmt* stmt = nullptr;
    if (!prep(db, sql, &stmt)) {
        telemetryErr(e, QStringLiteral("INTERNAL"), QStringLiteral("telemetry series query failed"));
        return false;
    }
    int index = 1;
    for (const QString& site : bindings.mid(0, scope.allSites ? 0 : scope.sites.size())) {
        sqlite3_bind_text(stmt, index++, site.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    }
    for (const QString& source : scope.sources) {
        sqlite3_bind_text(stmt, index++, source.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    }
    for (const QString& point : scope.pointCodes) {
        sqlite3_bind_text(stmt, index++, point.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    }
    sqlite3_bind_int(stmt, index, kMaxSummarySeries + 1);
    bool tooMany = false;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (series.size() >= kMaxSummarySeries) {
            tooMany = true;
            break;
        }
        series.append({colText(stmt, 0), colText(stmt, 1)});
    }
    sqlite3_finalize(stmt);
    if (tooMany) {
        telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("too many telemetry point series"));
        return false;
    }
    return true;
}

QJsonObject summarize(sqlite3* db, const TelemetryScope& scope, const QJsonObject& p,
                      ProjectError& e) {
    const QString fromText = p.value(QStringLiteral("from")).toString();
    const QString toText = p.value(QStringLiteral("to")).toString();
    QDateTime from, to;
    if (!parseUtcTimestamp(fromText, from) || !parseUtcTimestamp(toText, to)) {
        telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("from and to must be UTC ISO 8601"));
        return {};
    }
    if (from > to || from.secsTo(to) > kMaxQueryRangeSeconds) {
        telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("time range is invalid or too large"));
        return {};
    }
    qint64 bucketSeconds = 0;
    if (p.contains(QStringLiteral("bucketSeconds"))) {
        if (!integerParam(p, QStringLiteral("bucketSeconds"), 0, 1, 86400, bucketSeconds, e)) return {};
        if ((to.toSecsSinceEpoch() - from.toSecsSinceEpoch()) / bucketSeconds + 2 > kMaxSummaryBuckets + 1) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("too many buckets"));
            return {};
        }
    }
    qint64 expectedIntervalSeconds = 0;
    if (p.contains(QStringLiteral("expectedIntervalSeconds"))) {
        if (!integerParam(p, QStringLiteral("expectedIntervalSeconds"), 0, 1, 86400,
                          expectedIntervalSeconds, e)) return {};
    }
    qint64 sequenceGapThreshold = 1;
    if (p.contains(QStringLiteral("sequenceGapThreshold"))) {
        if (!integerParam(p, QStringLiteral("sequenceGapThreshold"), 1, 1, 10000,
                          sequenceGapThreshold, e)) return {};
    }
    bool hasThreshold = false;
    double threshold = 0;
    if (p.contains(QStringLiteral("threshold")) && !p.value(QStringLiteral("threshold")).isNull()) {
        if (!finiteDouble(p.value(QStringLiteral("threshold")), threshold)) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("threshold must be a finite number"));
            return {};
        }
        hasThreshold = true;
    }

    QVector<QPair<QString, QString>> series;
    if (!resolveSeries(db, scope, series, e)) return {};
    QJsonArray summaries;
    bool anyPartial = false;
    bool anyMissing = false;
    for (const auto& item : series) {
        const QJsonObject summary = summarizeSeries(db, item.first, item.second, from, to,
                                                    bucketSeconds, expectedIntervalSeconds,
                                                    sequenceGapThreshold, hasThreshold, threshold, e);
        if (e.isError()) return {};
        const QString coverage = summary.value(QStringLiteral("coverage")).toString();
        if (coverage == QStringLiteral("MISSING")) anyMissing = true;
        else if (coverage == QStringLiteral("PARTIAL")) anyPartial = true;
        summaries.append(summary);
    }
    QString aggregateCoverage = QStringLiteral("COMPLETE");
    if (series.isEmpty() || anyMissing) aggregateCoverage = summaries.isEmpty() ? QStringLiteral("MISSING") : QStringLiteral("PARTIAL");
    if (anyPartial) aggregateCoverage = QStringLiteral("PARTIAL");
    return QJsonObject{
        {QStringLiteral("summaries"), summaries},
        {QStringLiteral("count"), summaries.size()},
        {QStringLiteral("windowStart"), isoString(from)},
        {QStringLiteral("windowEnd"), isoString(to)},
        {QStringLiteral("coverage"), aggregateCoverage}
    };
}

qint64 envRetentionDays(const char* name, qint64 defaultValue) {
    bool ok = false;
    const qint64 value = qEnvironmentVariable(name).trimmed().toLongLong(&ok);
    return ok ? std::clamp<qint64>(value, 1, 3650) : defaultValue;
}

bool parseOptionalBool(const QJsonObject& p, const QString& key, bool defaultValue, bool& out, ProjectError& e) {
    if (!p.contains(key) || p.value(key).isNull()) {
        out = defaultValue;
        return true;
    }
    if (!p.value(key).isBool()) {
        telemetryErr(e, QStringLiteral("BAD_REQUEST"), key + QStringLiteral(" must be a boolean"));
        return false;
    }
    out = p.value(key).toBool();
    return true;
}

qint64 countRows(sqlite3* db, const QString& table) {
    sqlite3_stmt* stmt = nullptr;
    const QString sql = QStringLiteral("SELECT COUNT(*) FROM %1").arg(table);
    if (!prep(db, sql, &stmt)) return -1;
    const qint64 count = sqlite3_step(stmt) == SQLITE_ROW ? colInt(stmt, 0) : -1;
    sqlite3_finalize(stmt);
    return count;
}

} // namespace

bool DataStore::normalizeIngressMessage(const QString& ingressMessageId, ProjectError& e) {
    IngressRow row;
    if (!loadIngressRow(db_, ingressMessageId, row)) {
        telemetryErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("ingress message not found"));
        return false;
    }
    if (row.status == QStringLiteral("PROCESSED")) return true;
    if (row.status == QStringLiteral("FAILED")) {
        telemetryErr(e, QStringLiteral("CONFLICT"), QStringLiteral("ingress message normalization previously failed"));
        return false;
    }
    if (row.status != QStringLiteral("VALIDATED") && row.status != QStringLiteral("RETRYING")
        && row.status != QStringLiteral("NORMALIZED")) {
        telemetryErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress message is not ready for normalization"), true);
        return false;
    }
    auto markFailed = [&](const QString& code, bool retryable) {
        const QString ts = isoString(QDateTime::currentDateTimeUtc());
        sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
        const bool stateOk = updateIngressState(db_, row.id,
                                                retryable ? QStringLiteral("RETRYING") : QStringLiteral("FAILED"),
                                                code, ts);
        const bool healthOk = updateNormalizeHealth(db_, row.sourceId, 0, false, code);
        if (stateOk && healthOk) sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr);
        else sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        const QJsonObject detail{{QStringLiteral("receiptId"), row.id},
                                 {QStringLiteral("messageId"), row.messageId},
                                 {QStringLiteral("sourceId"), row.sourceId},
                                 {QStringLiteral("status"), retryable ? QStringLiteral("RETRYING") : QStringLiteral("FAILED")},
                                 {QStringLiteral("errorCode"), code}};
        audit(QStringLiteral("source:") + row.sourceId, QStringLiteral("INGRESS_NORMALIZE"),
              QStringLiteral("INGRESS"), row.id, QStringLiteral("FAILED"),
              QString::fromUtf8(QJsonDocument(detail).toJson(QJsonDocument::Compact)));
        telemetryErr(e, code, retryable ? QStringLiteral("ingress normalization will be retried")
                                        : QStringLiteral("ingress normalization failed"), retryable);
    };

    if (row.status == QStringLiteral("NORMALIZED")) {
        if (row.messageKind == QStringLiteral("telemetry") || row.messageKind == QStringLiteral("event")) {
            ProjectError ruleError;
            QDateTime evalTime;
            if (!parseUtcTimestamp(row.observedAt, evalTime)
                || !evaluateRiskRulesForMessage(row.siteId, row.areaId, row.observedAt, ruleError)) {
                markFailed(ruleError.code.isEmpty() ? QStringLiteral("VALIDATION_FAILED") : ruleError.code,
                           ruleError.retryable);
                return false;
            }
            if (row.messageKind == QStringLiteral("event")) updateStandardEventsProcessed(db_, row.id);
        }
        const QString ts = isoString(QDateTime::currentDateTimeUtc());
        if (!updateIngressState(db_, row.id, QStringLiteral("PROCESSED"), {}, ts)) {
            markFailed(QStringLiteral("UNAVAILABLE"), true);
            return false;
        }
        return true;
    }

    QJsonParseError parseError;
    const QJsonDocument rawDocument = QJsonDocument::fromJson(row.rawBody, &parseError);
    if (parseError.error != QJsonParseError::NoError || !rawDocument.isObject()) {
        markFailed(QStringLiteral("VALIDATION_FAILED"), false);
        return false;
    }
    const QJsonObject envelope = rawDocument.object();
    if (envelope.value(QStringLiteral("schemaVersion")).toString() != QStringLiteral("factoryguard.ingress/v1")
        || envelope.value(QStringLiteral("messageId")).toString() != row.messageId
        || envelope.value(QStringLiteral("messageKind")).toString() != row.messageKind
        || envelope.value(QStringLiteral("sourceId")).toString() != row.sourceId
        || envelope.value(QStringLiteral("sourceType")).toString() != row.sourceType
        || envelope.value(QStringLiteral("siteId")).toString() != row.siteId
        || envelope.value(QStringLiteral("areaId")).toString() != row.areaId) {
        markFailed(QStringLiteral("VALIDATION_FAILED"), false);
        return false;
    }
    qint64 envelopeVersion = 0;
    if (!integerValue(envelope.value(QStringLiteral("sourceTypeVersion")), envelopeVersion)
        || envelopeVersion != row.sourceTypeVersion) {
        markFailed(QStringLiteral("VALIDATION_FAILED"), false);
        return false;
    }
    SourceRuntime source;
    if (!loadSourceRuntime(db_, row.sourceId, source)
        || source.sourceType != row.sourceType || source.sourceTypeVersion != row.sourceTypeVersion
        || source.siteId != row.siteId || source.areaId != row.areaId) {
        markFailed(QStringLiteral("VALIDATION_FAILED"), false);
        return false;
    }
    if (row.messageKind == QStringLiteral("telemetry") || row.messageKind == QStringLiteral("event")) {
        const QJsonObject payload = envelope.value(QStringLiteral("payload")).toObject();
        if (row.messageKind == QStringLiteral("telemetry")) {
            // Reject an ambiguous multi-point sampleId before opening a write transaction.
            if (payload.value(QStringLiteral("sampleId")).isString()
                && payload.value(QStringLiteral("points")).toArray().size() != 1) {
                markFailed(QStringLiteral("VALIDATION_FAILED"), false);
                return false;
            }
        }
    }

    QElapsedTimer timer;
    timer.start();
    ProjectError normalizeError;
    bool retryableFailure = false;
    NormalizedCounts counts;
    bool stateChanged = false;
    bool hasExistingEvidence = false;
    if (row.messageKind == QStringLiteral("telemetry") || row.messageKind == QStringLiteral("event")) {
        sqlite3_stmt* evidenceStmt = nullptr;
        if (prep(db_,
                 "SELECT EXISTS(SELECT 1 FROM telemetry_sample WHERE ingress_message_id=?) "
                 "OR EXISTS(SELECT 1 FROM standard_event_v3 WHERE ingress_message_id=?)",
                 &evidenceStmt)) {
            sqlite3_bind_text(evidenceStmt, 1, row.id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(evidenceStmt, 2, row.id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(evidenceStmt) == SQLITE_ROW) hasExistingEvidence = sqlite3_column_int(evidenceStmt, 0) != 0;
            sqlite3_finalize(evidenceStmt);
        }
    }
    if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
        markFailed(QStringLiteral("UNAVAILABLE"), true);
        return false;
    }
    IngressRow current;
    if (!loadIngressRow(db_, row.id, current)) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        markFailed(QStringLiteral("UNAVAILABLE"), true);
        return false;
    }
    if (current.status == QStringLiteral("PROCESSED")) {
        sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr);
        return true;
    }
    if (current.status == QStringLiteral("NORMALIZED")) {
        sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr);
        return normalizeIngressMessage(row.id, e);
    }
    bool ok = false;
    if (row.messageKind == QStringLiteral("telemetry")) {
        ok = normalizeTelemetryPayload(db_, row, envelope, source, counts, normalizeError, retryableFailure);
        stateChanged = counts.samplesInserted > 0;
    } else if (row.messageKind == QStringLiteral("event")) {
        ok = normalizeEventPayload(db_, row, envelope, source, counts, normalizeError, retryableFailure);
        stateChanged = counts.eventsInserted > 0;
    } else {
        const QJsonObject payload = envelope.value(QStringLiteral("payload")).toObject();
        ok = validateHeartbeatPayload(payload, normalizeError);
    }
    if (!ok) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        markFailed(normalizeError.code.isEmpty() ? QStringLiteral("INTERNAL") : normalizeError.code,
                   retryableFailure || normalizeError.retryable);
        return false;
    }
    const QString normalizedAt = isoString(QDateTime::currentDateTimeUtc());
    ok = updateIngressState(db_, row.id, QStringLiteral("NORMALIZED"), {}, normalizedAt);
    if (!ok) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        markFailed(QStringLiteral("UNAVAILABLE"), true);
        return false;
    }
    // Keep the normalization state transition and Source health statistics in
    // the same transaction so a crash cannot leave a persisted state without
    // its corresponding health metrics (or vice versa).
    ok = updateNormalizeHealth(db_, row.sourceId, static_cast<double>(timer.elapsed()), true, {});
    if (!ok) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        markFailed(QStringLiteral("UNAVAILABLE"), true);
        return false;
    }
    if (!exec(db_, "COMMIT;", nullptr)) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        markFailed(QStringLiteral("UNAVAILABLE"), true);
        return false;
    }

    if (row.messageKind == QStringLiteral("telemetry") || row.messageKind == QStringLiteral("event")) {
        if (stateChanged || hasExistingEvidence) {
            ProjectError ruleError;
            if (!evaluateRiskRulesForMessage(row.siteId, row.areaId, row.observedAt, ruleError)) {
                const QString code = ruleError.code.isEmpty() ? QStringLiteral("UNAVAILABLE") : ruleError.code;
                markFailed(code, ruleError.retryable || code == QStringLiteral("UNAVAILABLE"));
                return false;
            }
        }
        if (row.messageKind == QStringLiteral("event") && !updateStandardEventsProcessed(db_, row.id)) {
            markFailed(QStringLiteral("UNAVAILABLE"), true);
            return false;
        }
    }
    const QString processedAt = isoString(QDateTime::currentDateTimeUtc());
    if (!updateIngressState(db_, row.id, QStringLiteral("PROCESSED"), {}, processedAt)) {
        markFailed(QStringLiteral("UNAVAILABLE"), true);
        return false;
    }
    const QJsonObject detail{{QStringLiteral("receiptId"), row.id},
                             {QStringLiteral("messageId"), row.messageId},
                             {QStringLiteral("sourceId"), row.sourceId},
                             {QStringLiteral("status"), QStringLiteral("PROCESSED")}};
    audit(QStringLiteral("source:") + row.sourceId, QStringLiteral("INGRESS_NORMALIZE"),
          QStringLiteral("INGRESS"), row.id, QStringLiteral("SUCCESS"),
          QString::fromUtf8(QJsonDocument(detail).toJson(QJsonDocument::Compact)));
    return true;
}

QJsonObject DataStore::methodTelemetry(const QString& method, const QJsonObject& p, ProjectError& e) {
    const auto resolveScope = [this](const QString& requester, const QJsonObject& params,
                                     TelemetryScope& scope, bool requireFilter,
                                     ProjectError& error) -> bool {
        if (requester.isEmpty()) {
            telemetryErr(error, QStringLiteral("BAD_REQUEST"), QStringLiteral("requesterUserId is required"));
            return false;
        }
        const QString siteId = params.value(QStringLiteral("siteId")).toString();
        if (!siteId.isEmpty()) {
            if (!safeId(siteId)) {
                telemetryErr(error, QStringLiteral("BAD_REQUEST"), QStringLiteral("siteId is invalid"));
                return false;
            }
            if (!authorize(requester, QStringLiteral("telemetry.view"), siteId, error)) return false;
            scope.sites.append(siteId);
        } else {
            if (!authorize(requester, QStringLiteral("telemetry.view"), {}, error)) return false;
            if (isRoot(requester)) {
                scope.allSites = true;
            } else {
                sqlite3_stmt* stmt = nullptr;
                if (!prep(db_, "SELECT site_id FROM user_site_scope WHERE user_id=? ORDER BY site_id", &stmt)) {
                    telemetryErr(error, QStringLiteral("INTERNAL"), QStringLiteral("site scope query failed"));
                    return false;
                }
                sqlite3_bind_text(stmt, 1, requester.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                while (sqlite3_step(stmt) == SQLITE_ROW) scope.sites.append(colText(stmt, 0));
                sqlite3_finalize(stmt);
            }
        }
        if (!stringListParam(params, QStringLiteral("sourceId"), QStringLiteral("sourceIds"),
                             scope.sources, error)) return false;
        if (!stringListParam(params, QStringLiteral("pointCode"), QStringLiteral("pointCodes"),
                             scope.pointCodes, error)) return false;
        for (const QString& sourceId : scope.sources) {
            sqlite3_stmt* stmt = nullptr;
            if (!prep(db_, "SELECT site_id FROM source WHERE id=?", &stmt)) {
                telemetryErr(error, QStringLiteral("INTERNAL"), QStringLiteral("source lookup failed"));
                return false;
            }
            sqlite3_bind_text(stmt, 1, sourceId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            const bool found = sqlite3_step(stmt) == SQLITE_ROW;
            const QString sourceSite = found ? colText(stmt, 0) : QString();
            sqlite3_finalize(stmt);
            if (!found) {
                telemetryErr(error, isRoot(requester) ? QStringLiteral("NOT_FOUND") : QStringLiteral("FORBIDDEN"),
                             QStringLiteral("source not found"));
                return false;
            }
            if (!scope.allSites && !scope.sites.contains(sourceSite)) {
                telemetryErr(error, QStringLiteral("FORBIDDEN"), QStringLiteral("permission denied"));
                return false;
            }
        }
        if (requireFilter && scope.sources.isEmpty() && scope.pointCodes.isEmpty()) {
            telemetryErr(error, QStringLiteral("BAD_REQUEST"),
                         QStringLiteral("sourceId, sourceIds, pointCode or pointCodes is required"));
            return false;
        }
        return true;
    };

    if (method == QStringLiteral("telemetry.sample.ingest")) {
        static const QSet<QString> allowed{
            QStringLiteral("requesterUserId"), QStringLiteral("ingressMessageId"), QStringLiteral("sourceId"),
            QStringLiteral("pointCode"), QStringLiteral("sampleId"), QStringLiteral("value"),
            QStringLiteral("unit"), QStringLiteral("quality")
        };
        if (!rejectUnknownParams(p, allowed, e)) return {};
        const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
        if (requester.isEmpty() || !isRoot(requester)) {
            telemetryErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can ingest normalized samples"));
            return {};
        }
        const QString ingressId = p.value(QStringLiteral("ingressMessageId")).toString();
        const QString pointCode = p.value(QStringLiteral("pointCode")).toString();
        if (!safeId(ingressId) || !safePointCode(pointCode)) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("ingressMessageId and pointCode are required"));
            return {};
        }
        IngressRow ingress;
        if (!loadIngressRow(db_, ingressId, ingress)) {
            telemetryErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("ingress message not found"));
            return {};
        }
        if (ingress.messageKind != QStringLiteral("telemetry")) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"),
                         QStringLiteral("normalized sample must reference a telemetry ingress message"));
            return {};
        }
        if (p.contains(QStringLiteral("sourceId")))
            if (p.value(QStringLiteral("sourceId")).toString() != ingress.sourceId) {
                telemetryErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("source does not match ingress message"));
                return {};
            }
        const QString sampleId = p.value(QStringLiteral("sampleId")).toString();
        if (!sampleId.isEmpty() && !safeId(sampleId)) {
            telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("sampleId is invalid"));
            return {};
        }
        PointDefinition definition;
        if (!loadPointDefinition(db_, ingress.sourceId, pointCode, definition)) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("telemetry point is not declared"));
            return {};
        }
        const QString quality = p.value(QStringLiteral("quality")).toString(QStringLiteral("GOOD"));
        ScalarValue scalar;
        if (!validateScalar(definition, p.value(QStringLiteral("value")), p.value(QStringLiteral("unit")),
                            quality, scalar, e)) return {};
        SampleInput sample;
        sample.id = newId();
        sample.sampleId = sampleId;
        sample.sourceId = ingress.sourceId;
        sample.sourcePointId = definition.id;
        sample.pointCode = pointCode;
        sample.siteId = ingress.siteId;
        sample.areaId = ingress.areaId;
        sample.observedAt = ingress.observedAt;
        sample.receivedAt = ingress.receivedAt;
        sample.scalar = scalar;
        sample.hasSequence = ingress.hasSequence;
        sample.sequence = ingress.sequence;
        sample.messageId = ingress.messageId;
        sample.ingressMessageId = ingress.id;
        sample.createdAt = now();
        ExistingSample existing;
        const SampleOutcome outcome = insertNormalizedSample(db_, sample, existing);
        if (outcome == SampleOutcome::Conflict) {
            telemetryErr(e, QStringLiteral("CONFLICT"), QStringLiteral("telemetry sample conflict"));
            return {};
        }
        if (outcome == SampleOutcome::Error) {
            telemetryErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("telemetry storage is unavailable"), true);
            return {};
        }
        if (outcome == SampleOutcome::Inserted) {
            ProjectError ruleError;
            if (!evaluateRiskRulesForMessage(ingress.siteId, ingress.areaId, ingress.observedAt, ruleError)) {
                e = ruleError;
                return {};
            }
        }
        audit(requester, QStringLiteral("TELEMETRY_SAMPLE_INGEST"), QStringLiteral("TELEMETRY_SAMPLE"),
              outcome == SampleOutcome::Inserted ? sample.id : existing.id, QStringLiteral("SUCCESS"),
              ingress.id);
        const QString id = outcome == SampleOutcome::Inserted ? sample.id : existing.id;
        const QJsonObject object = loadSampleById(db_, id);
        return QJsonObject{{QStringLiteral("status"), outcome == SampleOutcome::Inserted
                                                      ? QStringLiteral("INSERTED") : QStringLiteral("DUPLICATE")},
                           {QStringLiteral("sampleId"), object.value(QStringLiteral("sampleId"))},
                           {QStringLiteral("id"), id},
                           {QStringLiteral("sample"), object}};
    }

    if (method == QStringLiteral("telemetry.sample.query")) {
        static const QSet<QString> allowed{
            QStringLiteral("requesterUserId"), QStringLiteral("siteId"), QStringLiteral("sourceId"),
            QStringLiteral("sourceIds"), QStringLiteral("pointCode"), QStringLiteral("pointCodes"),
            QStringLiteral("mode"), QStringLiteral("from"), QStringLiteral("to"),
            QStringLiteral("limit"), QStringLiteral("cursor"), QStringLiteral("quality")
        };
        if (!rejectUnknownParams(p, allowed, e)) return {};
        const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
        TelemetryScope scope;
        if (!resolveScope(requester, p, scope, true, e)) return {};
        return querySamples(db_, scope, p, e);
    }

    if (method == QStringLiteral("telemetry.summary.query")) {
        static const QSet<QString> allowed{
            QStringLiteral("requesterUserId"), QStringLiteral("siteId"), QStringLiteral("sourceId"),
            QStringLiteral("sourceIds"), QStringLiteral("pointCode"), QStringLiteral("pointCodes"),
            QStringLiteral("from"), QStringLiteral("to"), QStringLiteral("bucketSeconds"),
            QStringLiteral("expectedIntervalSeconds"), QStringLiteral("threshold"),
            QStringLiteral("sequenceGapThreshold")
        };
        if (!rejectUnknownParams(p, allowed, e)) return {};
        const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
        TelemetryScope scope;
        if (!resolveScope(requester, p, scope, true, e)) return {};
        return summarize(db_, scope, p, e);
    }

    if (method == QStringLiteral("telemetry.retention.cleanup")) {
        static const QSet<QString> allowed{
            QStringLiteral("requesterUserId"), QStringLiteral("telemetryRetentionDays"),
            QStringLiteral("ingressRetentionDays"), QStringLiteral("dryRun"), QStringLiteral("asOf")
        };
        if (!rejectUnknownParams(p, allowed, e)) return {};
        const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
        if (requester.isEmpty() || !isRoot(requester)) {
            telemetryErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("only root can run retention cleanup"));
            return {};
        }
        qint64 telemetryDays = envRetentionDays("FG_TELEMETRY_RETENTION_DAYS", kDefaultTelemetryRetentionDays);
        qint64 ingressDays = envRetentionDays("FG_INGRESS_RETENTION_DAYS", kDefaultIngressRetentionDays);
        if (p.contains(QStringLiteral("telemetryRetentionDays"))) {
            if (!integerParam(p, QStringLiteral("telemetryRetentionDays"), telemetryDays, 1, 3650, telemetryDays, e))
                return {};
        }
        if (p.contains(QStringLiteral("ingressRetentionDays"))) {
            if (!integerParam(p, QStringLiteral("ingressRetentionDays"), ingressDays, 1, 3650, ingressDays, e))
                return {};
        }
        bool dryRun = false;
        if (!parseOptionalBool(p, QStringLiteral("dryRun"), false, dryRun, e)) return {};
        QDateTime asOf = QDateTime::currentDateTimeUtc();
        if (p.contains(QStringLiteral("asOf")) && !p.value(QStringLiteral("asOf")).isNull()) {
            if (!parseUtcTimestamp(p.value(QStringLiteral("asOf")).toString(), asOf)) {
                telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("asOf must be UTC ISO 8601"));
                return {};
            }
        }
        const qint64 nowDelta = std::llabs(QDateTime::currentDateTimeUtc().secsTo(asOf));
        if (nowDelta > 366LL * 24 * 3600) {
            telemetryErr(e, QStringLiteral("VALIDATION_FAILED"), QStringLiteral("asOf is outside the allowed test window"));
            return {};
        }
        const QString telemetryCutoff = isoString(asOf.addDays(-telemetryDays));
        const QString ingressCutoff = isoString(asOf.addDays(-ingressDays));
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            telemetryErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("retention transaction failed"), true);
            return {};
        }
        qint64 telemetryDeleted = 0;
        qint64 ingressDeleted = 0;
        bool ok = true;
        sqlite3_stmt* stmt = nullptr;
        const QString expiredSamplePredicate = QStringLiteral(
            "created_at<? AND NOT EXISTS (SELECT 1 FROM risk_trigger rt, json_each(rt.sample_ids_json) j "
            "WHERE j.value=telemetry_sample.id)");
        if (dryRun) {
            ok = prep(db_, QStringLiteral("SELECT COUNT(*) FROM telemetry_sample WHERE ") + expiredSamplePredicate, &stmt);
            if (ok) {
                sqlite3_bind_text(stmt, 1, telemetryCutoff.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                ok = sqlite3_step(stmt) == SQLITE_ROW;
                if (ok) telemetryDeleted = colInt(stmt, 0);
                sqlite3_finalize(stmt);
            }
        } else {
            ok = prep(db_, QStringLiteral("DELETE FROM telemetry_sample WHERE ") + expiredSamplePredicate, &stmt);
            if (ok) {
                sqlite3_bind_text(stmt, 1, telemetryCutoff.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                ok = sqlite3_step(stmt) == SQLITE_DONE;
                if (ok) telemetryDeleted = sqlite3_changes(db_);
                sqlite3_finalize(stmt);
            }
        }
        const QString ingressDeleteSql = QStringLiteral(
            "DELETE FROM ingress_message WHERE received_at<? AND status IN ('NORMALIZED','PROCESSED','FAILED') "
            "AND NOT EXISTS (SELECT 1 FROM telemetry_sample t WHERE t.ingress_message_id=ingress_message.id) "
            "AND NOT EXISTS (SELECT 1 FROM standard_event_v3 ev WHERE ev.ingress_message_id=ingress_message.id)");
        const QString ingressCountSql = QStringLiteral(
            "SELECT COUNT(*) FROM ingress_message WHERE received_at<? AND status IN ('NORMALIZED','PROCESSED','FAILED') "
            "AND NOT EXISTS (SELECT 1 FROM telemetry_sample t WHERE t.ingress_message_id=ingress_message.id) "
            "AND NOT EXISTS (SELECT 1 FROM standard_event_v3 ev WHERE ev.ingress_message_id=ingress_message.id)");
        if (ok) {
            stmt = nullptr;
            ok = prep(db_, dryRun ? ingressCountSql : ingressDeleteSql, &stmt);
            if (ok) {
                sqlite3_bind_text(stmt, 1, ingressCutoff.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                if (dryRun) {
                    ok = sqlite3_step(stmt) == SQLITE_ROW;
                    if (ok) ingressDeleted = colInt(stmt, 0);
                } else {
                    ok = sqlite3_step(stmt) == SQLITE_DONE;
                    if (ok) ingressDeleted = sqlite3_changes(db_);
                }
                sqlite3_finalize(stmt);
            }
        }
        const qint64 retainedTriggers = ok ? countRows(db_, QStringLiteral("risk_trigger")) : -1;
        const qint64 retainedAudit = ok ? countRows(db_, QStringLiteral("audit_log")) : -1;
        if (!ok || !exec(db_, dryRun ? "ROLLBACK;" : "COMMIT;", nullptr)) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            audit(requester, QStringLiteral("TELEMETRY_RETENTION_CLEANUP"), QStringLiteral("TELEMETRY"),
                  QStringLiteral("retention"), QStringLiteral("FAILED"), QStringLiteral("UNAVAILABLE"));
            telemetryErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("retention cleanup failed"), true);
            return {};
        }
        const QJsonObject result{
            {QStringLiteral("dryRun"), dryRun},
            {QStringLiteral("asOf"), isoString(asOf)},
            {QStringLiteral("telemetryRetentionDays"), static_cast<double>(telemetryDays)},
            {QStringLiteral("ingressRetentionDays"), static_cast<double>(ingressDays)},
            {QStringLiteral("telemetryCutoff"), telemetryCutoff},
            {QStringLiteral("ingressCutoff"), ingressCutoff},
            {QStringLiteral("telemetryDeleted"), static_cast<double>(telemetryDeleted)},
            {QStringLiteral("ingressDeleted"), static_cast<double>(ingressDeleted)},
            {QStringLiteral("retainedRiskTriggers"), static_cast<double>(std::max<qint64>(0, retainedTriggers))},
            {QStringLiteral("retainedAuditRows"), static_cast<double>(std::max<qint64>(0, retainedAudit))}
        };
        audit(requester, QStringLiteral("TELEMETRY_RETENTION_CLEANUP"), QStringLiteral("TELEMETRY"),
              QStringLiteral("retention"), QStringLiteral("SUCCESS"),
              QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact)));
        return result;
    }

    telemetryErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown telemetry method"));
    return {};
}

#include "data_store.h"
#include "crypto.h"
#include "telemetry_internal.h"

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

using namespace factoryguard::data_internal::telemetry;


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

#include "data_store.h"
#include "risk_internal.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

using namespace factoryguard::data_internal::risk;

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

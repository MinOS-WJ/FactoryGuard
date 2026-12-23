#include "data_store.h"
#include "crypto.h"
#include "risk_internal.h"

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

using namespace factoryguard::data_internal::risk;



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

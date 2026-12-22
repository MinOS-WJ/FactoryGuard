#include "data_store.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace {

void situationError(ProjectError& e, const QString& code, const QString& message,
                    bool retryable = false) {
    e.code = code;
    e.message = message;
    e.retryable = retryable;
}

QJsonObject parseObject(const QString& raw) {
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8());
    return doc.isObject() ? doc.object() : QJsonObject{};
}

bool safeId(const QString& value, int maxLength = 128) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9:._-]{1,128}$"));
    return !value.isEmpty() && value.size() <= maxLength && pattern.match(value).hasMatch();
}

bool safeText(const QString& value, int maxLength, bool allowEmpty = true) {
    if ((!allowEmpty && value.trimmed().isEmpty()) || value.size() > maxLength) return false;
    static const QRegularExpression control(
        QStringLiteral("[\\x{0000}-\\x{0008}\\x{000B}\\x{000C}\\x{000E}-\\x{001F}\\x{007F}]"));
    static const QRegularExpression unsafe(
        QStringLiteral("(?i)(?:<\\s*/?\\s*[a-z][^>]*>|javascript:|https?://|ftp://|"
                       "password\\s*[:=]|secret\\s*[:=]|api[_ -]?key\\s*[:=]|bearer\\s+)"));
    return !control.match(value).hasMatch() && !unsafe.match(value).hasMatch();
}

bool sensitiveKey(const QString& key) {
    static const QRegularExpression pattern(
        QStringLiteral("(?i)(secret|password|passwd|token|credential|cipher|api.?key|authorization|signature)"));
    return pattern.match(key).hasMatch();
}

QJsonValue sanitizedValue(const QJsonValue& value, int depth = 0) {
    if (depth > 6) return QString();
    if (value.isObject()) {
        const QJsonObject source = value.toObject();
        QJsonObject out;
        for (auto it = source.begin(); it != source.end(); ++it) {
            if (sensitiveKey(it.key())) continue;
            out.insert(it.key(), sanitizedValue(it.value(), depth + 1));
        }
        return out;
    }
    if (value.isArray()) {
        QJsonArray out;
        for (const QJsonValue& item : value.toArray()) out.append(sanitizedValue(item, depth + 1));
        return out;
    }
    if (value.isString()) return value.toString().left(500);
    return value;
}

bool validEventType(const QString& type) {
    static const QSet<QString> allowed{
        QStringLiteral("SOURCE_CREATED"), QStringLiteral("SOURCE_UPDATED"),
        QStringLiteral("SOURCE_DISABLED"), QStringLiteral("SOURCE_HEALTH_CHANGED"), QStringLiteral("SOURCE_CREDENTIAL_CHANGED"),
        QStringLiteral("INGRESS_MESSAGE_ACCEPTED"), QStringLiteral("INGRESS_BATCH_ACCEPTED"),
        QStringLiteral("RISK_TRIGGER_CREATED"), QStringLiteral("RISK_TRIGGER_CLEARED"),
        QStringLiteral("RISK_RULE_CHANGED"), QStringLiteral("INCIDENT_CREATED"),
        QStringLiteral("INCIDENT_UPDATED"), QStringLiteral("INCIDENT_CLOSED"),
        QStringLiteral("DEVICE_IMPORTED"), QStringLiteral("DEVICE_UPDATED"),
        QStringLiteral("CONNECTOR_CHANGED"), QStringLiteral("CONNECTOR_HEALTH_CHANGED"),
        QStringLiteral("CONNECTOR_CREDENTIAL_CHANGED"), QStringLiteral("TELEMETRY_COVERAGE_CHANGED"),
        QStringLiteral("TOPOLOGY_CHANGED"), QStringLiteral("SCENARIO_CHANGED"),
        QStringLiteral("DEVICE_NETWORK_IMPORTED"), QStringLiteral("AGENT_REPORT_READY")};
    return allowed.contains(type) || type.startsWith(QStringLiteral("TOPOLOGY_"));
}

bool validSeverity(const QString& severity) {
    return severity == QStringLiteral("low") || severity == QStringLiteral("medium")
        || severity == QStringLiteral("high") || severity == QStringLiteral("critical");
}

QJsonObject eventRow(sqlite3_stmt* stmt, int offset = 0) {
    auto text = [stmt](int col) {
        const auto* value = sqlite3_column_text(stmt, col);
        return value ? QString::fromUtf8(reinterpret_cast<const char*>(value)) : QString();
    };
    return QJsonObject{
        {QStringLiteral("seq"), static_cast<qint64>(sqlite3_column_int64(stmt, offset))},
        {QStringLiteral("siteId"), text(offset + 1)},
        {QStringLiteral("eventType"), text(offset + 2)},
        {QStringLiteral("entityId"), text(offset + 3)},
        {QStringLiteral("severity"), text(offset + 4)},
        {QStringLiteral("reason"), text(offset + 5)},
        {QStringLiteral("payload"), parseObject(text(offset + 6))},
        {QStringLiteral("createdAt"), text(offset + 7)}};
}

} // namespace

void DataStore::emitSituationEvent(const QString& siteId, const QString& eventType,
                                   const QString& entityId, const QString& severity,
                                   const QString& reason, const QJsonObject& payload) {
    if (!db_) return;
    if (!validEventType(eventType)) return;
    const QString normalizedSeverity = validSeverity(severity) ? severity : QStringLiteral("low");
    const QString ts = now();
    const QByteArray encoded = QJsonDocument(sanitizedValue(payload).toObject()).toJson(QJsonDocument::Compact);
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO situation_event(site_id,event_type,entity_id,severity,reason,payload_json,created_at) "
            "VALUES(?,?,?,?,?,?,?)", -1, &stmt, nullptr) != SQLITE_OK) return;
    sqlite3_bind_text(stmt, 1, siteId.left(128).toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, eventType.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, entityId.left(128).toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, normalizedSeverity.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, reason.left(300).toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, encoded.constData(), encoded.size(), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 7, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) == SQLITE_DONE) {
        const qint64 seq = sqlite3_last_insert_rowid(db_);
        pendingEvents_.append(QJsonObject{
            {QStringLiteral("seq"), seq}, {QStringLiteral("siteId"), siteId},
            {QStringLiteral("eventType"), eventType}, {QStringLiteral("entityId"), entityId},
            {QStringLiteral("severity"), normalizedSeverity}, {QStringLiteral("reason"), reason},
            {QStringLiteral("payload"), sanitizedValue(payload)}, {QStringLiteral("createdAt"), ts}});
    }
    sqlite3_finalize(stmt);
}

QJsonArray DataStore::takePendingEvents() {
    QJsonArray out;
    for (const QJsonObject& event : pendingEvents_) out.append(event);
    pendingEvents_.clear();
    return out;
}

QJsonObject DataStore::methodSituation(const QString& method, const QJsonObject& p, ProjectError& e) {
    if (method == QStringLiteral("situation.event.append")) {
        if (currentCallerModule_ != QStringLiteral("fg-core")
            && currentCallerModule_ != QStringLiteral("fg-agent")) {
            situationError(e, QStringLiteral("FORBIDDEN"), QStringLiteral("internal event caller only"));
            return {};
        }
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        const QString type = p.value(QStringLiteral("eventType")).toString();
        const QString entity = p.value(QStringLiteral("entityId")).toString();
        const QString severity = p.value(QStringLiteral("severity")).toString(QStringLiteral("low"));
        const QString reason = p.value(QStringLiteral("reason")).toString();
        const QJsonObject payload = p.value(QStringLiteral("payload")).toObject();
        if (!safeId(uid) || !safeId(site) || !validEventType(type) || !validSeverity(severity)
            || !safeText(reason, 300)) {
            situationError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid situation event"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("agent.view"), site, e)) {
            e = ProjectError{};
            if (!authorize(uid, QStringLiteral("device.view"), site, e)
                && !authorize(uid, QStringLiteral("topology.view"), site, e)) {
                if (!e.isError()) situationError(e, QStringLiteral("FORBIDDEN"), QStringLiteral("permission denied"));
                return {};
            }
        }
        emitSituationEvent(site, type, entity.left(128), severity, reason, payload);
        int latestSeq = 0;
        if (sqlite3_stmt* stmt = nullptr;
            sqlite3_prepare_v2(db_, "SELECT COALESCE(MAX(seq),0) FROM situation_event", -1, &stmt, nullptr) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW) latestSeq = sqlite3_column_int(stmt, 0);
            sqlite3_finalize(stmt);
        }
        return QJsonObject{{QStringLiteral("accepted"), true}, {QStringLiteral("latestSeq"), latestSeq}};
    }

    if (method == QStringLiteral("events.recent") || method == QStringLiteral("events.subscribe")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        if (!safeId(uid)) {
            situationError(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("requester is required"));
            return {};
        }
        if (!site.isEmpty() && !safeId(site)) {
            situationError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid siteId"));
            return {};
        }
        const bool hasAgent = authorize(uid, QStringLiteral("agent.view"), site, e);
        if (!hasAgent) {
            e = ProjectError{};
            if (!authorize(uid, QStringLiteral("device.view"), site, e)
                && !authorize(uid, QStringLiteral("topology.view"), site, e)) {
                if (!e.isError()) situationError(e, QStringLiteral("FORBIDDEN"), QStringLiteral("permission denied"));
                return {};
            }
        }
        int latestSeq = 0;
        if (sqlite3_stmt* stmt = nullptr;
            sqlite3_prepare_v2(db_, "SELECT COALESCE(MAX(seq),0) FROM situation_event", -1, &stmt, nullptr) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW) latestSeq = sqlite3_column_int(stmt, 0);
            sqlite3_finalize(stmt);
        }
        const int sinceSeq = std::max(0, p.value(QStringLiteral("sinceSeq")).toInt(0));
        const int limit = std::clamp(p.value(QStringLiteral("limit")).toInt(50), 1, 200);
        QString sql = QStringLiteral(
            "SELECT seq,site_id,event_type,entity_id,severity,reason,payload_json,created_at "
            "FROM situation_event WHERE seq>?");
        if (!site.isEmpty()) sql += QStringLiteral(" AND site_id=?");
        sql += QStringLiteral(" ORDER BY seq DESC LIMIT ?");
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql.toUtf8().constData(), -1, &stmt, nullptr) != SQLITE_OK) {
            situationError(e, QStringLiteral("INTERNAL"), QStringLiteral("event query failed"));
            return {};
        }
        int bind = 1;
        sqlite3_bind_int(stmt, bind++, sinceSeq);
        if (!site.isEmpty()) sqlite3_bind_text(stmt, bind++, site.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, bind, limit);
        QJsonArray events;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QJsonObject event = eventRow(stmt);
            if (userInSite(uid, event.value(QStringLiteral("siteId")).toString())) events.append(event);
        }
        sqlite3_finalize(stmt);
        return QJsonObject{{QStringLiteral("events"), events},
                           {QStringLiteral("latestSeq"), latestSeq},
                           {QStringLiteral("sinceSeq"), sinceSeq},
                           {QStringLiteral("resyncRequired"), sinceSeq > 0 && latestSeq - sinceSeq > 1000}};
    }

    if (method == QStringLiteral("agent.event.cursor")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        if (!safeId(uid)) {
            situationError(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("requester is required"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("agent.view"), site, e)) return {};
        int latestSeq = 0;
        if (sqlite3_stmt* stmt = nullptr;
            sqlite3_prepare_v2(db_, "SELECT COALESCE(MAX(seq),0) FROM situation_event", -1, &stmt, nullptr) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW) latestSeq = sqlite3_column_int(stmt, 0);
            sqlite3_finalize(stmt);
        }
        int lastSeq = 0;
        const QString sql = site.isEmpty()
            ? QStringLiteral("SELECT COALESCE(MAX(last_event_seq),0) FROM agent_situation_state")
            : QStringLiteral("SELECT COALESCE(last_event_seq,0) FROM agent_situation_state WHERE site_id=?");
        if (sqlite3_stmt* stmt = nullptr;
            sqlite3_prepare_v2(db_, sql.toUtf8().constData(), -1, &stmt, nullptr) == SQLITE_OK) {
            if (!site.isEmpty()) sqlite3_bind_text(stmt, 1, site.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) lastSeq = sqlite3_column_int(stmt, 0);
            sqlite3_finalize(stmt);
        }
        return QJsonObject{{QStringLiteral("lastEventSeq"), lastSeq},
                           {QStringLiteral("latestEventSeq"), latestSeq}};
    }

    if (method == QStringLiteral("agent.event.ack")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        const int lastEventSeq = std::max(0, p.value(QStringLiteral("lastEventSeq")).toInt(0));
        if (!safeId(uid) || !safeId(site)) {
            situationError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid event ack"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("agent.view"), site, e)) return {};
        const QString ts = now();
        sqlite3_stmt* state = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT INTO agent_situation_state(site_id,last_event_seq,last_report_id,last_report_at,updated_at) "
                "VALUES(?,?, '',NULL,?) ON CONFLICT(site_id) DO UPDATE SET "
                "last_event_seq=MAX(last_event_seq,excluded.last_event_seq),updated_at=excluded.updated_at",
                -1, &state, nullptr) != SQLITE_OK) {
            situationError(e, QStringLiteral("INTERNAL"), QStringLiteral("event cursor update failed"));
            return {};
        }
        sqlite3_bind_text(state, 1, site.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(state, 2, lastEventSeq);
        sqlite3_bind_text(state, 3, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool ok = sqlite3_step(state) == SQLITE_DONE;
        sqlite3_finalize(state);
        if (!ok) {
            situationError(e, QStringLiteral("INTERNAL"), QStringLiteral("event cursor update failed"));
            return {};
        }
        return QJsonObject{{QStringLiteral("siteId"), site}, {QStringLiteral("lastEventSeq"), lastEventSeq}};
    }

    if (method == QStringLiteral("agent.events.list")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        if (!safeId(uid)) {
            situationError(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("requester is required"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("agent.view"), site, e)) return {};
        const int limit = std::clamp(p.value(QStringLiteral("limit")).toInt(50), 1, 100);
        QString sql = QStringLiteral(
            "SELECT id,report_id,event_key,event_type,site_id,area_id,severity,status,title,summary,"
            "suggestions_json,citations_json,hypotheses_json,created_at FROM agent_event_brief");
        if (!site.isEmpty()) sql += QStringLiteral(" WHERE site_id=?");
        sql += QStringLiteral(" ORDER BY created_at DESC,id DESC LIMIT ?");
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql.toUtf8().constData(), -1, &stmt, nullptr) != SQLITE_OK) {
            situationError(e, QStringLiteral("INTERNAL"), QStringLiteral("agent event query failed"));
            return {};
        }
        int bind = 1;
        if (!site.isEmpty()) sqlite3_bind_text(stmt, bind++, site.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, bind, limit);
        QJsonArray events;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QString rowSite = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4)));
            if (!userInSite(uid, rowSite)) continue;
            auto text = [stmt](int col) {
                const auto* value = sqlite3_column_text(stmt, col);
                return value ? QString::fromUtf8(reinterpret_cast<const char*>(value)) : QString();
            };
            events.append(QJsonObject{
                {QStringLiteral("id"), text(0)},
                {QStringLiteral("reportId"), text(1)},
                {QStringLiteral("eventKey"), text(2)},
                {QStringLiteral("eventType"), text(3)},
                {QStringLiteral("siteId"), rowSite},
                {QStringLiteral("areaId"), text(5)},
                {QStringLiteral("severity"), text(6)},
                {QStringLiteral("status"), text(7)},
                {QStringLiteral("title"), text(8)},
                {QStringLiteral("summary"), text(9)},
                {QStringLiteral("suggestions"), QJsonDocument::fromJson(text(10).toUtf8()).array()},
                {QStringLiteral("citations"), QJsonDocument::fromJson(text(11).toUtf8()).array()},
                {QStringLiteral("hypotheses"), QJsonDocument::fromJson(text(12).toUtf8()).array()},
                {QStringLiteral("createdAt"), text(13)}});
        }
        sqlite3_finalize(stmt);
        return QJsonObject{{QStringLiteral("events"), events}};
    }

    if (method == QStringLiteral("agent.event_brief.save")) {
        const QString uid = p.value(QStringLiteral("requesterUserId")).toString();
        const QString reportId = p.value(QStringLiteral("reportId")).toString();
        const QString eventKey = p.value(QStringLiteral("eventKey")).toString();
        const QString eventType = p.value(QStringLiteral("eventType")).toString();
        const QString site = p.value(QStringLiteral("siteId")).toString();
        const QString area = p.value(QStringLiteral("areaId")).toString();
        const QString severity = p.value(QStringLiteral("severity")).toString(QStringLiteral("low"));
        const QString title = p.value(QStringLiteral("title")).toString().trimmed();
        const QString summary = p.value(QStringLiteral("summary")).toString().trimmed();
        if (!safeId(uid) || !safeId(reportId) || !safeId(eventKey) || !safeId(site)
            || !safeText(title, 200, false) || !safeText(summary, 1000, false)
            || !validSeverity(severity)) {
            situationError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid event brief"));
            return {};
        }
        if (!authorize(uid, QStringLiteral("agent.view"), site, e)) return {};
        const QJsonArray suggestions = p.value(QStringLiteral("suggestions")).toArray();
        const QJsonArray citations = p.value(QStringLiteral("citations")).toArray();
        const QJsonArray hypotheses = p.value(QStringLiteral("hypotheses")).toArray();
        const int requestedEventSeq = std::max(0, p.value(QStringLiteral("eventSeq")).toInt(0));
        if (suggestions.size() > 20 || citations.size() > 50 || hypotheses.size() > 20) {
            situationError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("event brief is too large"));
            return {};
        }
        const QString id = newId();
        const QString ts = now();
        const QByteArray suggestionJson = QJsonDocument(suggestions).toJson(QJsonDocument::Compact);
        const QByteArray citationJson = QJsonDocument(citations).toJson(QJsonDocument::Compact);
        const QByteArray hypothesisJson = QJsonDocument(hypotheses).toJson(QJsonDocument::Compact);
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT INTO agent_event_brief(id,report_id,event_key,event_type,site_id,area_id,severity,status,title,summary,suggestions_json,citations_json,hypotheses_json,created_at) "
                "VALUES(?,?,?,?,?,?,?,'OPEN',?,?,?,?,?,?) "
                "ON CONFLICT(report_id,event_key) DO UPDATE SET event_type=excluded.event_type,area_id=excluded.area_id,severity=excluded.severity,title=excluded.title,summary=excluded.summary,suggestions_json=excluded.suggestions_json,citations_json=excluded.citations_json,hypotheses_json=excluded.hypotheses_json",
                -1, &stmt, nullptr) != SQLITE_OK) {
            situationError(e, QStringLiteral("INTERNAL"), QStringLiteral("event brief save failed"));
            return {};
        }
        sqlite3_bind_text(stmt, 1, id.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, reportId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, eventKey.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, eventType.left(64).toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, site.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 6, area.left(128).toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 7, severity.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 8, title.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 9, summary.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 10, suggestionJson.constData(), suggestionJson.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 11, citationJson.constData(), citationJson.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 12, hypothesisJson.constData(), hypothesisJson.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 13, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            situationError(e, QStringLiteral("INTERNAL"), QStringLiteral("event brief save failed"));
            return {};
        }
        int latestSeq = requestedEventSeq;
        if (latestSeq == 0) {
            sqlite3_stmt* cursor = nullptr;
            if (sqlite3_prepare_v2(db_, "SELECT COALESCE(MAX(seq),0) FROM situation_event WHERE site_id=?", -1, &cursor, nullptr) == SQLITE_OK) {
                sqlite3_bind_text(cursor, 1, site.toUtf8().constData(), -1, SQLITE_TRANSIENT);
                if (sqlite3_step(cursor) == SQLITE_ROW) latestSeq = sqlite3_column_int(cursor, 0);
                sqlite3_finalize(cursor);
            }
        }
        if (sqlite3_stmt* state = nullptr;
            sqlite3_prepare_v2(db_,
                "INSERT INTO agent_situation_state(site_id,last_event_seq,last_report_id,last_report_at,updated_at) "
                "VALUES(?,?,?,?,?) ON CONFLICT(site_id) DO UPDATE SET "
                "last_event_seq=MAX(last_event_seq,excluded.last_event_seq),last_report_id=excluded.last_report_id,"
                "last_report_at=excluded.last_report_at,updated_at=excluded.updated_at",
                -1, &state, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(state, 1, site.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(state, 2, latestSeq);
            sqlite3_bind_text(state, 3, reportId.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(state, 4, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(state, 5, ts.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_step(state);
            sqlite3_finalize(state);
        }
        return QJsonObject{{QStringLiteral("briefId"), id}, {QStringLiteral("saved"), true}};
    }

    situationError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown situation method"));
    return {};
}

#include "data_store.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <sqlite3.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>

namespace {

QString gFailure;

bool require(bool condition, const QString& message) {
    if (condition) return true;
    if (gFailure.isEmpty()) gFailure = message;
    return false;
}

PeerIdentity coreCaller() {
    PeerIdentity identity;
    identity.module = QStringLiteral("fg-core");
    identity.trusted = true;
    return identity;
}

PeerIdentity mediaCaller() {
    PeerIdentity identity;
    identity.module = QStringLiteral("fg-media");
    identity.trusted = true;
    return identity;
}

QJsonObject dispatchOk(DataStore& store, const QString& method, const QJsonObject& params,
                       ProjectError* errorOut = nullptr, const PeerIdentity& caller = coreCaller()) {
    ProjectError error;
    const QJsonObject result = store.dispatch(method, params, {}, caller, error);
    if (errorOut) *errorOut = error;
    if (error.isError() && gFailure.isEmpty()) {
        gFailure = QStringLiteral("%1 failed: %2 (%3)").arg(method, error.code, error.message);
    }
    return result;
}

bool expectError(DataStore& store, const QString& method, const QJsonObject& params,
                 const QString& expectedCode, const QString& label,
                 const PeerIdentity& caller = coreCaller()) {
    ProjectError error;
    store.dispatch(method, params, {}, caller, error);
    if (error.code != expectedCode) {
        gFailure = QStringLiteral("%1: expected %2, got %3 (%4)")
                       .arg(label, expectedCode, error.code, error.message);
        return false;
    }
    return true;
}

sqlite3* openSqlite(const QString& path) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(path.toUtf8().constData(), &db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return nullptr;
    }
    sqlite3_busy_timeout(db, 5000);
    return db;
}

QString scalarText(sqlite3* db, const QString& sql) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, &stmt, nullptr) != SQLITE_OK) return {};
    QString value;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const auto* text = sqlite3_column_text(stmt, 0);
        if (text) value = QString::fromUtf8(reinterpret_cast<const char*>(text));
    }
    sqlite3_finalize(stmt);
    return value;
}

qint64 scalarInt(sqlite3* db, const QString& sql, bool* ok = nullptr) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, &stmt, nullptr) != SQLITE_OK) {
        if (ok) *ok = false;
        return 0;
    }
    qint64 value = 0;
    const bool row = sqlite3_step(stmt) == SQLITE_ROW;
    if (row) value = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    if (ok) *ok = row;
    return value;
}

bool tableExists(sqlite3* db, const QString& table) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?",
                           -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(stmt, 1, table.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    const bool exists = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return exists;
}

bool columnNotNull(sqlite3* db, const QString& table, const QString& column, bool& found) {
    found = false;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, QStringLiteral("PRAGMA table_info(%1)").arg(table).toUtf8().constData(),
                           -1, &stmt, nullptr) != SQLITE_OK) return false;
    bool notNull = false;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const auto* name = sqlite3_column_text(stmt, 1);
        if (name && QString::fromUtf8(reinterpret_cast<const char*>(name)) == column) {
            found = true;
            notNull = sqlite3_column_int(stmt, 3) == 1;
            break;
        }
    }
    sqlite3_finalize(stmt);
    return notNull;
}

bool jsonContainsText(const QJsonValue& value, const QString& needle) {
    if (needle.isEmpty()) return false;
    if (value.isString()) return value.toString().contains(needle);
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (it.key().contains(needle)) return true;
            if (jsonContainsText(it.value(), needle)) return true;
        }
    } else if (value.isArray()) {
        for (const QJsonValue& item : value.toArray()) {
            if (jsonContainsText(item, needle)) return true;
        }
    }
    return false;
}

bool jsonContainsKey(const QJsonValue& value, const QString& key) {
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        if (object.contains(key)) return true;
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (jsonContainsKey(it.value(), key)) return true;
        }
    } else if (value.isArray()) {
        for (const QJsonValue& item : value.toArray()) {
            if (jsonContainsKey(item, key)) return true;
        }
    }
    return false;
}

QString createNode(DataStore& store, const QString& name, const QString& kind,
                   const QString& remark = {}) {
    const QJsonObject node = dispatchOk(store, QStringLiteral("topology.node.upsert"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                    {QStringLiteral("areaId"), QStringLiteral("area-east")},
                    {QStringLiteral("nodeKind"), kind},
                    {QStringLiteral("refType"), QStringLiteral("VIRTUAL")},
                    {QStringLiteral("displayName"), name},
                    {QStringLiteral("protocol"), QStringLiteral("modbus_tcp")},
                    {QStringLiteral("previewMode"), QStringLiteral("TELEMETRY")},
                    {QStringLiteral("remark"), remark}});
    return node.value(QStringLiteral("nodeId")).toString();
}

bool bootstrap(DataStore& store, const QString& dataDir, QString* errorOut) {
    QString openError;
    if (!store.open(&openError)) {
        if (errorOut) *errorOut = openError;
        return false;
    }
    const QJsonObject boot = dispatchOk(store, QStringLiteral("auth.bootstrap_root"),
        QJsonObject{{QStringLiteral("username"), QStringLiteral("root")},
                    {QStringLiteral("displayName"), QStringLiteral("Root")},
                    {QStringLiteral("password"), QStringLiteral("StrongTestPassword1!")},
                    {QStringLiteral("bootstrapKey"), QStringLiteral("0123456789abcdef0123456789abcdef")}});
    return boot.value(QStringLiteral("initialized")).toBool();
}

struct TopologyIds {
    QString sensorNode;
    QString pressureNode;
    QString edgeId;
    QString scenarioId;
    QString linkedScenarioId;
    QString scenarioLinkId;
    QString connectorInstanceId;
};

bool testSchemaAndMigration(DataStore& store, const QString& dataDir) {
    Q_UNUSED(store);
    const QString dbPath = QDir(dataDir).filePath(QStringLiteral("factoryguard.db"));
    sqlite3* db = openSqlite(dbPath);
    if (!require(db != nullptr, QStringLiteral("cannot open sqlite database"))) return false;

    const QString history = scalarText(db,
        QStringLiteral("SELECT status FROM migration_history WHERE version=4"));
    if (!require(history == QStringLiteral("COMPLETED"),
                 QStringLiteral("V4 migration history is not COMPLETED"))) {
        sqlite3_close(db);
        return false;
    }
    bool ok = false;
    const qint64 userVersion = scalarInt(db, QStringLiteral("PRAGMA user_version"), &ok);
    if (!require(ok && userVersion == 4, QStringLiteral("PRAGMA user_version is not 4"))) {
        sqlite3_close(db);
        return false;
    }
    const qint64 connectorTypes = scalarInt(db,
        QStringLiteral("SELECT COUNT(*) FROM connector_type"), &ok);
    if (!require(ok && connectorTypes == 9,
                 QStringLiteral("connector_type seed count is not 9"))) {
        sqlite3_close(db);
        return false;
    }
    for (const QString& table : {QStringLiteral("connector_instance"),
                                 QStringLiteral("connector_credential"),
                                 QStringLiteral("topology_node"),
                                 QStringLiteral("topology_edge"),
                                 QStringLiteral("scenario"),
                                 QStringLiteral("scenario_node"),
                                 QStringLiteral("scenario_link"),
                                 QStringLiteral("situation_event"),
                                 QStringLiteral("agent_situation_state"),
                                 QStringLiteral("agent_event_brief")}) {
        if (!require(tableExists(db, table),
                     QStringLiteral("V4 table missing: ") + table)) {
            sqlite3_close(db);
            return false;
        }
    }
    const qint64 seededNodes = scalarInt(db,
        QStringLiteral("SELECT COUNT(*) FROM topology_node WHERE ref_type='DEVICE'"), &ok);
    if (!require(ok && seededNodes >= 4,
                 QStringLiteral("legacy devices were not backfilled into topology_node"))) {
        sqlite3_close(db);
        return false;
    }
    for (const QString& table : {QStringLiteral("incident"), QStringLiteral("raw_event"),
                                 QStringLiteral("standard_event"), QStringLiteral("evidence_clip")}) {
        bool found = false;
        const bool notNull = columnNotNull(db, table, QStringLiteral("channel_id"), found);
        if (!require(found && notNull,
                     QStringLiteral("V4 unexpectedly changed legacy NOT NULL constraint on ")
                         + table + QStringLiteral(".channel_id"))) {
            sqlite3_close(db);
            return false;
        }
    }
    sqlite3_close(db);
    return true;
}

bool testTopology(DataStore& store, TopologyIds& ids) {
    ids.sensorNode = createNode(store, QStringLiteral("反应釜温度传感器"),
                                QStringLiteral("SENSOR"),
                                QStringLiteral("与反应釜压力传感器共址，供电来自同一控制柜"));
    if (!require(!ids.sensorNode.isEmpty(), QStringLiteral("sensor node not created"))) return false;
    ids.pressureNode = createNode(store, QStringLiteral("反应釜压力传感器"),
                                  QStringLiteral("SENSOR"),
                                  QStringLiteral("与反应釜温度传感器工艺关联"));
    if (!require(!ids.pressureNode.isEmpty(), QStringLiteral("pressure node not created"))) return false;

    const QJsonObject edge = dispatchOk(store, QStringLiteral("topology.edge.upsert"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                    {QStringLiteral("sourceNodeId"), ids.sensorNode},
                    {QStringLiteral("targetNodeId"), ids.pressureNode},
                    {QStringLiteral("relationType"), QStringLiteral("PROCESS")},
                    {QStringLiteral("direction"), QStringLiteral("UNDIRECTED")},
                    {QStringLiteral("remark"), QStringLiteral("同一反应釜的工艺关联")}});
    ids.edgeId = edge.value(QStringLiteral("edgeId")).toString();
    if (!require(!ids.edgeId.isEmpty(), QStringLiteral("topology edge not created"))) return false;

    const QJsonObject scenario = dispatchOk(store, QStringLiteral("topology.scenario.upsert"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                    {QStringLiteral("areaId"), QStringLiteral("area-east")},
                    {QStringLiteral("name"), QStringLiteral("反应釜区工艺闭包")},
                    {QStringLiteral("color"), QStringLiteral("#2f7d6d")},
                    {QStringLiteral("remark"), QStringLiteral("反应釜温度与压力构成工艺闭包")},
                    {QStringLiteral("nodeIds"), QJsonArray{ids.sensorNode, ids.pressureNode}}});
    ids.scenarioId = scenario.value(QStringLiteral("scenarioId")).toString();
    if (!require(!ids.scenarioId.isEmpty(), QStringLiteral("scenario not created"))) return false;

    const QJsonObject linked = dispatchOk(store, QStringLiteral("topology.scenario.upsert"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                    {QStringLiteral("areaId"), QStringLiteral("area-east")},
                    {QStringLiteral("name"), QStringLiteral("公用工程闭包")},
                    {QStringLiteral("color"), QStringLiteral("#4d7c9a")},
                    {QStringLiteral("remark"), QStringLiteral("为反应釜区提供公用工程")},
                    {QStringLiteral("nodeIds"), QJsonArray{ids.pressureNode}}});
    ids.linkedScenarioId = linked.value(QStringLiteral("scenarioId")).toString();
    if (!require(!ids.linkedScenarioId.isEmpty(), QStringLiteral("linked scenario not created"))) return false;

    const QJsonObject link = dispatchOk(store, QStringLiteral("topology.scenario_link.upsert"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                    {QStringLiteral("sourceScenarioId"), ids.scenarioId},
                    {QStringLiteral("targetScenarioId"), ids.linkedScenarioId},
                    {QStringLiteral("relationType"), QStringLiteral("DEPENDENCY")},
                    {QStringLiteral("direction"), QStringLiteral("DIRECTED")},
                    {QStringLiteral("remark"), QStringLiteral("工艺闭包依赖公用工程")}});
    ids.scenarioLinkId = link.value(QStringLiteral("linkId")).toString();
    if (!require(!ids.scenarioLinkId.isEmpty(), QStringLiteral("scenario link not created"))) return false;

    const QJsonObject graph = dispatchOk(store, QStringLiteral("topology.graph.query"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                    {QStringLiteral("scenarioId"), ids.scenarioId}});
    bool foundScenario = false;
    for (const QJsonValue& value : graph.value(QStringLiteral("scenarios")).toArray()) {
        const QJsonObject item = value.toObject();
        if (item.value(QStringLiteral("id")).toString() != ids.scenarioId) continue;
        foundScenario = item.value(QStringLiteral("nodeIds")).toArray().size() == 2
            && item.value(QStringLiteral("linkedScenarioIds")).toArray().contains(ids.linkedScenarioId);
    }
    if (!require(foundScenario, QStringLiteral("scenario closure or linked scenario missing from graph"))) {
        return false;
    }

    const QJsonObject preview = dispatchOk(store, QStringLiteral("topology.node.preview"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("nodeId"), ids.sensorNode}});
    bool peerFound = false;
    for (const QJsonValue& value : preview.value(QStringLiteral("edges")).toArray()) {
        const QJsonObject edgeItem = value.toObject();
        if (edgeItem.value(QStringLiteral("peerNodeId")).toString() == ids.pressureNode
            && edgeItem.value(QStringLiteral("relationType")).toString() == QStringLiteral("PROCESS")) {
            peerFound = true;
        }
    }
    if (!require(peerFound, QStringLiteral("node preview does not expose related peer"))) return false;
    bool scenarioFound = false;
    for (const QJsonValue& value : preview.value(QStringLiteral("scenarios")).toArray()) {
        if (value.toObject().value(QStringLiteral("scenarioId")).toString() == ids.scenarioId) {
            scenarioFound = true;
        }
    }
    if (!require(scenarioFound, QStringLiteral("node preview does not expose scenario membership"))) return false;

    // Cross-site node/edge must be rejected. Create a second site via import.
    const QJsonObject otherSiteImport = dispatchOk(store, QStringLiteral("topology.import"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("schemaVersion"), QStringLiteral("factoryguard.device-network/v1")},
                    {QStringLiteral("sites"), QJsonArray{QJsonObject{
                        {QStringLiteral("id"), QStringLiteral("site-other")},
                        {QStringLiteral("name"), QStringLiteral("其他园区")}}}},
                    {QStringLiteral("areas"), QJsonArray{QJsonObject{
                        {QStringLiteral("id"), QStringLiteral("area-other")},
                        {QStringLiteral("siteId"), QStringLiteral("site-other")},
                        {QStringLiteral("name"), QStringLiteral("其他区域")}}}},
                    {QStringLiteral("devices"), QJsonArray{}},
                    {QStringLiteral("sources"), QJsonArray{}},
                    {QStringLiteral("connectors"), QJsonArray{}},
                    {QStringLiteral("nodes"), QJsonArray{}},
                    {QStringLiteral("edges"), QJsonArray{}},
                    {QStringLiteral("scenarios"), QJsonArray{}},
                    {QStringLiteral("scenarioLinks"), QJsonArray{}}});
    if (!require(otherSiteImport.value(QStringLiteral("imported")).toBool(),
                 QStringLiteral("cannot create second site for cross-site test"))) return false;
    const QString otherNode = dispatchOk(store, QStringLiteral("topology.node.upsert"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-other")},
                    {QStringLiteral("areaId"), QStringLiteral("area-other")},
                    {QStringLiteral("nodeKind"), QStringLiteral("EQUIPMENT")},
                    {QStringLiteral("refType"), QStringLiteral("VIRTUAL")},
                    {QStringLiteral("displayName"), QStringLiteral("跨场所测试节点")}}).value(QStringLiteral("nodeId")).toString();
    if (!require(!otherNode.isEmpty(), QStringLiteral("second node not created"))) return false;
    return expectError(store, QStringLiteral("topology.edge.upsert"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                    {QStringLiteral("sourceNodeId"), ids.sensorNode},
                    {QStringLiteral("targetNodeId"), otherNode},
                    {QStringLiteral("relationType"), QStringLiteral("CUSTOM")}},
        QStringLiteral("VALIDATION_FAILED"), QStringLiteral("cross-site edge"));
}

bool testConnector(DataStore& store, TopologyIds& ids) {
    const QJsonObject types = dispatchOk(store, QStringLiteral("connector.type.list"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")}});
    if (!require(types.value(QStringLiteral("connectorTypes")).toArray().size() == 9,
                 QStringLiteral("connector type list is not 9"))) {
        return false;
    }

    const QJsonObject created = dispatchOk(store, QStringLiteral("connector.instance.create"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("connectorId"), QStringLiteral("modbus_tcp")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                    {QStringLiteral("areaId"), QStringLiteral("area-east")},
                    {QStringLiteral("displayName"), QStringLiteral("1# 反应釜 Modbus 网关")},
                    {QStringLiteral("config"), QJsonObject{{QStringLiteral("host"), QStringLiteral("192.168.10.11")},
                                                          {QStringLiteral("port"), 502},
                                                          {QStringLiteral("unitId"), 1}}},
                    {QStringLiteral("pointMapping"), QJsonArray{
                        QJsonObject{{QStringLiteral("pointCode"), QStringLiteral("temp")},
                                    {QStringLiteral("functionCode"), 3},
                                    {QStringLiteral("address"), 40001},
                                    {QStringLiteral("dataType"), QStringLiteral("number")}}}}});
    ids.connectorInstanceId = created.value(QStringLiteral("connectorInstanceId")).toString();
    if (!require(!ids.connectorInstanceId.isEmpty(), QStringLiteral("connector instance not created"))) return false;

    // Sensitive keys in connector config must be rejected.
    if (!expectError(store, QStringLiteral("connector.instance.create"),
            QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                        {QStringLiteral("connectorId"), QStringLiteral("modbus_tcp")},
                        {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                        {QStringLiteral("displayName"), QStringLiteral("敏感配置测试")},
                        {QStringLiteral("config"), QJsonObject{{QStringLiteral("host"), QStringLiteral("10.0.0.1")},
                                                              {QStringLiteral("password"), QStringLiteral("leak-me")}}}},
            QStringLiteral("VALIDATION_FAILED"), QStringLiteral("connector sensitive config"))) {
        return false;
    }

    const QJsonObject health = dispatchOk(store, QStringLiteral("connector.instance.health"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("connectorInstanceId"), ids.connectorInstanceId},
                    {QStringLiteral("status"), QStringLiteral("DEGRADED")},
                    {QStringLiteral("lastErrorCode"), QStringLiteral("TIMEOUT")}});
    if (!require(health.value(QStringLiteral("updated")).toBool(),
                 QStringLiteral("connector health not updated"))) return false;

    const QString firstSecret = QStringLiteral("modbus-secret-1234567890");
    const QJsonObject credential = dispatchOk(store, QStringLiteral("connector.credential.create"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("connectorInstanceId"), ids.connectorInstanceId},
                    {QStringLiteral("credentialType"), QStringLiteral("PROTOCOL")},
                    {QStringLiteral("secret"), firstSecret}});
    const QString credentialId = credential.value(QStringLiteral("credentialId")).toString();
    if (!require(credential.value(QStringLiteral("secret")).toString() == firstSecret
                     && !credentialId.isEmpty(),
                 QStringLiteral("credential create did not return one-time secret"))) {
        return false;
    }
    if (!require(jsonContainsKey(credential, QStringLiteral("oneTimeSecret")),
                 QStringLiteral("one-time secret flag missing"))) return false;

    const QJsonObject detail = dispatchOk(store, QStringLiteral("connector.instance.get"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("connectorId"), ids.connectorInstanceId}});
    if (!require(!jsonContainsText(detail, firstSecret)
                     && !jsonContainsKey(detail, QStringLiteral("secretCipher"))
                     && !jsonContainsKey(detail, QStringLiteral("secret_cipher"))
                     && !jsonContainsKey(detail, QStringLiteral("secret")),
                 QStringLiteral("connector detail leaked secret material"))) {
        return false;
    }
    const QJsonObject connector = detail.value(QStringLiteral("connector")).toObject();
    if (!require(connector.value(QStringLiteral("status")).toString() == QStringLiteral("DEGRADED"),
                 QStringLiteral("connector status not persisted"))) return false;
    if (!require(connector.value(QStringLiteral("pointMapping")).isArray(),
                 QStringLiteral("connector pointMapping array not preserved"))) return false;

    const QJsonObject rotated = dispatchOk(store, QStringLiteral("connector.credential.rotate"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("connectorInstanceId"), ids.connectorInstanceId},
                    {QStringLiteral("credentialType"), QStringLiteral("PROTOCOL")}});
    const QString rotatedSecret = rotated.value(QStringLiteral("secret")).toString();
    if (!require(!rotatedSecret.isEmpty() && rotatedSecret != firstSecret,
                 QStringLiteral("credential rotate did not return a new secret"))) {
        return false;
    }
    const QString rotatedId = rotated.value(QStringLiteral("credentialId")).toString();
    const QJsonObject afterRotate = dispatchOk(store, QStringLiteral("connector.instance.get"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("connectorId"), ids.connectorInstanceId}});
    bool oldDisabled = false;
    bool newActive = false;
    for (const QJsonValue& value : afterRotate.value(QStringLiteral("credentials")).toArray()) {
        const QJsonObject item = value.toObject();
        if (item.value(QStringLiteral("credentialId")).toString() == credentialId
            && item.value(QStringLiteral("status")).toString() != QStringLiteral("ACTIVE")) oldDisabled = true;
        if (item.value(QStringLiteral("credentialId")).toString() == rotatedId
            && item.value(QStringLiteral("status")).toString() == QStringLiteral("ACTIVE")) newActive = true;
    }
    if (!require(oldDisabled && newActive,
                 QStringLiteral("rotation did not disable old credential / activate new credential"))) {
        return false;
    }

    // Non-root cannot manage credentials.
    const QJsonObject user = dispatchOk(store, QStringLiteral("user.create"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("username"), QStringLiteral("connector-operator")},
                    {QStringLiteral("displayName"), QStringLiteral("Connector Operator")},
                    {QStringLiteral("password"), QStringLiteral("StrongOperatorPassword1!")}});
    const QString operatorId = user.value(QStringLiteral("user")).toObject()
                                   .value(QStringLiteral("id")).toString();
    if (!require(!operatorId.isEmpty(), QStringLiteral("operator user not created"))) return false;
    if (!expectError(store, QStringLiteral("connector.credential.create"),
            QJsonObject{{QStringLiteral("requesterUserId"), operatorId},
                        {QStringLiteral("connectorInstanceId"), ids.connectorInstanceId},
                        {QStringLiteral("secret"), QStringLiteral("operator-secret-123456")}},
            QStringLiteral("FORBIDDEN"), QStringLiteral("non-root connector credential"))) {
        return false;
    }

    const QJsonObject disabled = dispatchOk(store, QStringLiteral("connector.credential.disable"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("connectorInstanceId"), ids.connectorInstanceId},
                    {QStringLiteral("credentialId"), rotatedId}});
    return require(disabled.value(QStringLiteral("disabled")).toBool(),
                   QStringLiteral("connector credential not disabled"));
}

bool testSituationEvents(DataStore& store, const TopologyIds& ids) {
    // Internal event append: only fg-core/fg-agent allowed.
    if (!expectError(store, QStringLiteral("situation.event.append"),
            QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                        {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                        {QStringLiteral("eventType"), QStringLiteral("TOPOLOGY_CHANGED")},
                        {QStringLiteral("entityId"), ids.sensorNode}},
            QStringLiteral("FORBIDDEN"), QStringLiteral("non-core event append"), mediaCaller())) {
        return false;
    }
    const QJsonObject appended = dispatchOk(store, QStringLiteral("situation.event.append"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                    {QStringLiteral("eventType"), QStringLiteral("TOPOLOGY_CHANGED")},
                    {QStringLiteral("entityId"), ids.sensorNode},
                    {QStringLiteral("severity"), QStringLiteral("medium")},
                    {QStringLiteral("reason"), QStringLiteral("selftest-secret-redaction")},
                    {QStringLiteral("payload"), QJsonObject{
                        {QStringLiteral("note"), QStringLiteral("visible-note")},
                        {QStringLiteral("password"), QStringLiteral("plain-password-value")},
                        {QStringLiteral("secret"), QStringLiteral("plain-secret-value")},
                        {QStringLiteral("nested"), QJsonObject{
                            {QStringLiteral("token"), QStringLiteral("nested-token-value")}}}}}});
    if (!require(appended.value(QStringLiteral("accepted")).toBool(),
                 QStringLiteral("situation event append failed"))) return false;

    const QJsonObject recent = dispatchOk(store, QStringLiteral("events.recent"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                    {QStringLiteral("limit"), 200}});
    const QJsonArray events = recent.value(QStringLiteral("events")).toArray();
    if (!require(events.size() > 0, QStringLiteral("no situation events recorded"))) return false;
    bool sawTopology = false;
    bool sawScenario = false;
    bool sawConnector = false;
    bool sawHealth = false;
    bool sawCredential = false;
    bool sawRedacted = false;
    bool leaked = false;
    for (const QJsonValue& value : events) {
        const QJsonObject event = value.toObject();
        const QString type = event.value(QStringLiteral("eventType")).toString();
        if (type == QStringLiteral("TOPOLOGY_CHANGED")) sawTopology = true;
        if (type == QStringLiteral("SCENARIO_CHANGED")) sawScenario = true;
        if (type == QStringLiteral("CONNECTOR_CHANGED")) sawConnector = true;
        if (type == QStringLiteral("CONNECTOR_HEALTH_CHANGED")) sawHealth = true;
        if (type == QStringLiteral("CONNECTOR_CREDENTIAL_CHANGED")) sawCredential = true;
        const QJsonObject payload = event.value(QStringLiteral("payload")).toObject();
        if (event.value(QStringLiteral("reason")).toString() == QStringLiteral("selftest-secret-redaction")) {
            sawRedacted = payload.value(QStringLiteral("note")).toString() == QStringLiteral("visible-note")
                && !payload.contains(QStringLiteral("password"))
                && !payload.contains(QStringLiteral("secret"));
        }
        if (jsonContainsText(event, QStringLiteral("plain-password-value"))
            || jsonContainsText(event, QStringLiteral("plain-secret-value"))
            || jsonContainsText(event, QStringLiteral("nested-token-value"))
            || jsonContainsText(event, QStringLiteral("modbus-secret-1234567890"))) {
            leaked = true;
        }
    }
    if (!require(sawTopology && sawScenario && sawConnector && sawHealth && sawCredential,
                 QStringLiteral("expected business event types are missing"))) {
        return false;
    }
    if (!require(sawRedacted && !leaked,
                 QStringLiteral("event payload secret redaction failed"))) return false;

    const QJsonObject cursorBefore = dispatchOk(store, QStringLiteral("agent.event.cursor"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")}});
    const int latestSeq = cursorBefore.value(QStringLiteral("latestEventSeq")).toInt();
    if (!require(latestSeq > 0, QStringLiteral("event cursor latestEventSeq is zero"))) return false;
    const QJsonObject acked = dispatchOk(store, QStringLiteral("agent.event.ack"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                    {QStringLiteral("lastEventSeq"), latestSeq}});
    if (!require(acked.value(QStringLiteral("lastEventSeq")).toInt() == latestSeq,
                 QStringLiteral("event ack did not persist"))) return false;
    const QJsonObject cursorAfter = dispatchOk(store, QStringLiteral("agent.event.cursor"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")}});
    if (!require(cursorAfter.value(QStringLiteral("lastEventSeq")).toInt() == latestSeq,
                 QStringLiteral("event cursor did not advance after ack"))) return false;

    const QJsonObject saved = dispatchOk(store, QStringLiteral("agent.event_brief.save"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("reportId"), QStringLiteral("report-selftest")},
                    {QStringLiteral("eventKey"), QStringLiteral("evt-selftest")},
                    {QStringLiteral("eventType"), QStringLiteral("CONNECTOR_HEALTH_CHANGED")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                    {QStringLiteral("areaId"), QStringLiteral("area-east")},
                    {QStringLiteral("severity"), QStringLiteral("medium")},
                    {QStringLiteral("title"), QStringLiteral("连接器状态异常")},
                    {QStringLiteral("summary"), QStringLiteral("Modbus 网关状态为 DEGRADED，需核对通信链路。")},
                    {QStringLiteral("suggestions"), QJsonArray{QStringLiteral("检查网关供电与网络连通性")}},
                    {QStringLiteral("citations"), QJsonArray{QJsonObject{
                        {QStringLiteral("factId"), QStringLiteral("connector:selftest")},
                        {QStringLiteral("label"), QStringLiteral("连接器事实")}}}},
                    {QStringLiteral("hypotheses"), QJsonArray{QStringLiteral("可能是通信链路中断或适配器异常")}},
                    {QStringLiteral("eventSeq"), latestSeq}});
    if (!require(saved.value(QStringLiteral("saved")).toBool(),
                 QStringLiteral("agent event brief save failed"))) return false;

    const QJsonObject list = dispatchOk(store, QStringLiteral("agent.events.list"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")},
                    {QStringLiteral("limit"), 20}});
    bool briefFound = false;
    for (const QJsonValue& value : list.value(QStringLiteral("events")).toArray()) {
        const QJsonObject item = value.toObject();
        if (item.value(QStringLiteral("eventKey")).toString() == QStringLiteral("evt-selftest")
            && item.value(QStringLiteral("hypotheses")).toArray().size() == 1
            && item.value(QStringLiteral("suggestions")).toArray().size() == 1) {
            briefFound = true;
        }
    }
    return require(briefFound, QStringLiteral("agent event brief not listed"));
}

bool testUserManagement(DataStore& store) {
    const QJsonObject created = dispatchOk(store, QStringLiteral("user.create"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("username"), QStringLiteral("reset-target")},
                    {QStringLiteral("displayName"), QStringLiteral("Reset Target")},
                    {QStringLiteral("password"), QStringLiteral("InitialPassword123!")}});
    const QString userId = created.value(QStringLiteral("user")).toObject()
                               .value(QStringLiteral("id")).toString();
    if (!require(!userId.isEmpty(), QStringLiteral("user.create failed"))) return false;

    const QJsonObject listed = dispatchOk(store, QStringLiteral("user.list"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")}});
    bool listedWithFlag = false;
    for (const QJsonValue& value : listed.value(QStringLiteral("users")).toArray()) {
        const QJsonObject item = value.toObject();
        if (item.value(QStringLiteral("id")).toString() == userId
            && item.value(QStringLiteral("mustChangePassword")).toBool()
            && item.contains(QStringLiteral("createdAt"))) {
            listedWithFlag = true;
        }
    }
    if (!require(listedWithFlag, QStringLiteral("user.list missing mustChangePassword metadata"))) {
        return false;
    }

    const QJsonObject updated = dispatchOk(store, QStringLiteral("user.update"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("userId"), userId},
                    {QStringLiteral("displayName"), QStringLiteral("Reset Target Updated")}});
    if (!require(updated.value(QStringLiteral("displayName")).toString()
                     == QStringLiteral("Reset Target Updated"),
                 QStringLiteral("user.update failed"))) {
        return false;
    }

    // Non-root cannot manage users.
    if (!expectError(store, QStringLiteral("user.update"),
            QJsonObject{{QStringLiteral("requesterUserId"), userId},
                        {QStringLiteral("userId"), userId},
                        {QStringLiteral("displayName"), QStringLiteral("Self Update")}},
            QStringLiteral("FORBIDDEN"), QStringLiteral("non-root user update"))) {
        return false;
    }

    // Root cannot be disabled or reset through admin endpoints.
    if (!expectError(store, QStringLiteral("user.status.set"),
            QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                        {QStringLiteral("userId"), QStringLiteral("user-root")},
                        {QStringLiteral("status"), QStringLiteral("DISABLED")}},
            QStringLiteral("CONFLICT"), QStringLiteral("disable root"))) {
        return false;
    }
    if (!expectError(store, QStringLiteral("user.password.reset"),
            QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                        {QStringLiteral("userId"), QStringLiteral("user-root")},
                        {QStringLiteral("password"), QStringLiteral("RootResetPassword123!")}},
            QStringLiteral("CONFLICT"), QStringLiteral("admin reset root password"))) {
        return false;
    }

    // Admin resets forgotten password; sessions are revoked and change is forced.
    const QString temporaryPassword = QStringLiteral("TemporaryPassword123!");
    const QJsonObject reset = dispatchOk(store, QStringLiteral("user.password.reset"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("userId"), userId},
                    {QStringLiteral("password"), temporaryPassword},
                    {QStringLiteral("requireChange"), true}});
    if (!require(reset.value(QStringLiteral("updated")).toBool()
                     && reset.value(QStringLiteral("mustChangePassword")).toBool(),
                 QStringLiteral("admin password reset failed"))) {
        return false;
    }
    if (!expectError(store, QStringLiteral("auth.login"),
            QJsonObject{{QStringLiteral("username"), QStringLiteral("reset-target")},
                        {QStringLiteral("password"), QStringLiteral("InitialPassword123!")}},
            QStringLiteral("UNAUTHORIZED"), QStringLiteral("old password after reset"))) {
        return false;
    }
    const QJsonObject loginAfterReset = dispatchOk(store, QStringLiteral("auth.login"),
        QJsonObject{{QStringLiteral("username"), QStringLiteral("reset-target")},
                    {QStringLiteral("password"), temporaryPassword}});
    if (!require(loginAfterReset.value(QStringLiteral("user")).toObject()
                     .value(QStringLiteral("mustChangePassword")).toBool(),
                 QStringLiteral("reset login did not require password change"))) {
        return false;
    }

    // Self-service change password: wrong current rejected, correct current accepted.
    if (!expectError(store, QStringLiteral("auth.change_password"),
            QJsonObject{{QStringLiteral("requesterUserId"), userId},
                        {QStringLiteral("currentPassword"), QStringLiteral("WrongPassword123!")},
                        {QStringLiteral("newPassword"), QStringLiteral("ChangedPassword456!")}},
            QStringLiteral("UNAUTHORIZED"), QStringLiteral("change password wrong current"))) {
        return false;
    }
    const QString finalPassword = QStringLiteral("ChangedPassword456!");
    const QJsonObject changed = dispatchOk(store, QStringLiteral("auth.change_password"),
        QJsonObject{{QStringLiteral("requesterUserId"), userId},
                    {QStringLiteral("currentPassword"), temporaryPassword},
                    {QStringLiteral("newPassword"), finalPassword}});
    if (!require(changed.value(QStringLiteral("updated")).toBool()
                     && changed.value(QStringLiteral("reauthRequired")).toBool(),
                 QStringLiteral("self password change failed"))) {
        return false;
    }
    const QJsonObject loginAfterChange = dispatchOk(store, QStringLiteral("auth.login"),
        QJsonObject{{QStringLiteral("username"), QStringLiteral("reset-target")},
                    {QStringLiteral("password"), finalPassword}});
    if (!require(!loginAfterChange.value(QStringLiteral("user")).toObject()
                     .value(QStringLiteral("mustChangePassword")).toBool(),
                 QStringLiteral("password change did not clear mustChangePassword"))) {
        return false;
    }

    // Disable user revokes access; re-enable restores it.
    const QJsonObject disabled = dispatchOk(store, QStringLiteral("user.status.set"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("userId"), userId},
                    {QStringLiteral("status"), QStringLiteral("DISABLED")}});
    if (!require(disabled.value(QStringLiteral("status")).toString() == QStringLiteral("DISABLED"),
                 QStringLiteral("user disable failed"))) {
        return false;
    }
    if (!expectError(store, QStringLiteral("auth.login"),
            QJsonObject{{QStringLiteral("username"), QStringLiteral("reset-target")},
                        {QStringLiteral("password"), finalPassword}},
            QStringLiteral("UNAUTHORIZED"), QStringLiteral("disabled user login"))) {
        return false;
    }
    dispatchOk(store, QStringLiteral("user.status.set"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("userId"), userId},
                    {QStringLiteral("status"), QStringLiteral("ACTIVE")}});
    return true;
}

bool testIncidentAssist(DataStore& store) {
    const QJsonObject ingested = dispatchOk(store, QStringLiteral("event.ingest"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("channelId"), QStringLiteral("ch-1")},
                    {QStringLiteral("sourceType"), QStringLiteral("camera")},
                    {QStringLiteral("sourceId"), QStringLiteral("dev-ch1")},
                    {QStringLiteral("eventType"), QStringLiteral("intrusion")},
                    {QStringLiteral("severity"), QStringLiteral("high")},
                    {QStringLiteral("dedupKey"), QStringLiteral("assist-selftest-dedup")},
                    {QStringLiteral("payload"), QJsonObject{{QStringLiteral("zone"), QStringLiteral("east-gate")}}}});
    const QString eventId = ingested.value(QStringLiteral("eventId")).toString();
    if (!require(!eventId.isEmpty(), QStringLiteral("event.ingest failed for incident assist"))) {
        return false;
    }
    const QJsonObject created = dispatchOk(store, QStringLiteral("incident.create"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("eventId"), eventId},
                    {QStringLiteral("channelId"), QStringLiteral("ch-1")},
                    {QStringLiteral("title"), QStringLiteral("东门区域入侵告警")},
                    {QStringLiteral("description"), QStringLiteral("模拟东门区域检测到人员入侵")},
                    {QStringLiteral("severity"), QStringLiteral("high")},
                    {QStringLiteral("idempotencyKey"), QStringLiteral("assist-selftest-incident")}});
    const QString incidentId = created.value(QStringLiteral("id")).toString();
    if (!require(!incidentId.isEmpty(), QStringLiteral("incident.create failed for assist"))) {
        return false;
    }

    const QJsonObject assist = dispatchOk(store, QStringLiteral("incident.assist"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("incidentId"), incidentId}});
    const QJsonObject summary = assist.value(QStringLiteral("summary")).toObject();
    if (!require(!summary.value(QStringLiteral("text")).toString().trimmed().isEmpty()
                     && !summary.value(QStringLiteral("source")).toString().isEmpty(),
                 QStringLiteral("incident assist summary is empty"))) {
        return false;
    }
    const QJsonObject advice = assist.value(QStringLiteral("advice")).toObject();
    if (!require(assist.value(QStringLiteral("suggestions")).toArray().size() >= 2
                     && !assist.value(QStringLiteral("disclosure")).toString().isEmpty(),
                 QStringLiteral("incident assist suggestions or disclosure missing"))) {
        return false;
    }
    if (!require(advice.value(QStringLiteral("text")).toString().size() >= 20
                     && advice.value(QStringLiteral("text")).toString().contains(QStringLiteral("。")),
                 QStringLiteral("incident assist single advice paragraph missing"))) {
        return false;
    }
    bool foundSelfNode = false;
    for (const QJsonValue& value : assist.value(QStringLiteral("relatedNodes")).toArray()) {
        const QJsonObject node = value.toObject();
        if (node.value(QStringLiteral("id")).toString() == QStringLiteral("node-device-dev-ch1")
            && node.value(QStringLiteral("relation")).toString() == QStringLiteral("SELF")) {
            foundSelfNode = true;
        }
    }
    if (!require(foundSelfNode, QStringLiteral("incident assist missing related topology node"))) {
        return false;
    }
    bool foundEvent = false;
    for (const QJsonValue& value : assist.value(QStringLiteral("relatedEvents")).toArray()) {
        if (value.toObject().value(QStringLiteral("eventType")).toString()
            == QStringLiteral("INCIDENT_CREATED")) {
            foundEvent = true;
        }
    }
    if (!require(foundEvent, QStringLiteral("incident assist missing related situation event"))) {
        return false;
    }

    // Assist must be read-only.
    const QJsonObject detail = dispatchOk(store, QStringLiteral("incident.detail"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("incidentId"), incidentId}});
    if (!require(detail.value(QStringLiteral("status")).toString() == QStringLiteral("OPEN"),
                 QStringLiteral("incident.assist unexpectedly changed incident status"))) {
        return false;
    }

    // Non-root without incident.view must be denied.
    const QJsonObject outsider = dispatchOk(store, QStringLiteral("user.create"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("username"), QStringLiteral("assist-outsider")},
                    {QStringLiteral("displayName"), QStringLiteral("Assist Outsider")},
                    {QStringLiteral("password"), QStringLiteral("OutsiderPassword123!")}});
    const QString outsiderId = outsider.value(QStringLiteral("user")).toObject()
                                   .value(QStringLiteral("id")).toString();
    return expectError(store, QStringLiteral("incident.assist"),
        QJsonObject{{QStringLiteral("requesterUserId"), outsiderId},
                    {QStringLiteral("incidentId"), incidentId}},
        QStringLiteral("FORBIDDEN"), QStringLiteral("incident assist permission"));
}

bool testExportImport(DataStore& store, const QString& rootDir, TopologyIds& ids) {
    const QJsonObject exported = dispatchOk(store, QStringLiteral("topology.export"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")}});
    if (!require(exported.value(QStringLiteral("schemaVersion")).toString()
                     == QStringLiteral("factoryguard.device-network/v1"),
                 QStringLiteral("export schemaVersion is wrong"))) return false;
    for (const QString& key : {QStringLiteral("sites"), QStringLiteral("areas"),
                               QStringLiteral("devices"), QStringLiteral("sources"),
                               QStringLiteral("connectors"), QStringLiteral("nodes"),
                               QStringLiteral("edges"), QStringLiteral("scenarios"),
                               QStringLiteral("scenarioLinks")}) {
        if (!require(exported.contains(key) && exported.value(key).isArray(),
                     QStringLiteral("export missing array: ") + key)) {
            return false;
        }
    }

    const QString secondDir = QDir(rootDir).filePath(QStringLiteral("import-target"));
    DataStore second(secondDir);
    QString error;
    if (!require(bootstrap(second, secondDir, &error),
                 QStringLiteral("cannot bootstrap import target store: ") + error)) {
        return false;
    }
    QJsonObject importParams = exported;
    importParams.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    const QJsonObject imported = dispatchOk(second, QStringLiteral("topology.import"), importParams);
    if (!require(imported.value(QStringLiteral("imported")).toBool(),
                 QStringLiteral("device network import failed"))) {
        return false;
    }
    const QJsonObject graph = dispatchOk(second, QStringLiteral("topology.graph.query"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("siteId"), QStringLiteral("site-demo")}});
    const int nodes = graph.value(QStringLiteral("nodes")).toArray().size();
    const int edges = graph.value(QStringLiteral("edges")).toArray().size();
    const int scenarios = graph.value(QStringLiteral("scenarios")).toArray().size();
    if (!require(nodes >= 6 && edges >= 1 && scenarios >= 2,
                 QStringLiteral("imported graph does not contain topology"))) return false;

    const QJsonObject detail = dispatchOk(second, QStringLiteral("connector.instance.get"),
        QJsonObject{{QStringLiteral("requesterUserId"), QStringLiteral("user-root")},
                    {QStringLiteral("connectorId"), ids.connectorInstanceId}});
    const QJsonObject connector = detail.value(QStringLiteral("connector")).toObject();
    if (!require(connector.value(QStringLiteral("displayName")).toString()
                     == QStringLiteral("1# 反应釜 Modbus 网关"),
                 QStringLiteral("imported connector missing"))) return false;
    if (!require(connector.value(QStringLiteral("pointMapping")).isArray(),
                 QStringLiteral("imported connector pointMapping lost array shape"))) return false;

    // Import must reject sensitive connector config.
    QJsonObject bad = exported;
    bad.insert(QStringLiteral("requesterUserId"), QStringLiteral("user-root"));
    QJsonArray connectors = bad.value(QStringLiteral("connectors")).toArray();
    if (!connectors.isEmpty()) {
        QJsonObject first = connectors.first().toObject();
        first.insert(QStringLiteral("config"), QJsonObject{{QStringLiteral("password"), QStringLiteral("leak")}});
        connectors.replace(0, first);
        bad.insert(QStringLiteral("connectors"), connectors);
        if (!expectError(second, QStringLiteral("topology.import"), bad,
                QStringLiteral("VALIDATION_FAILED"), QStringLiteral("import sensitive connector config"))) {
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("fg-data-phase3prep-selftest"));
    QTemporaryDir temp;
    if (!temp.isValid()) {
        std::fprintf(stderr, "phase3prep selftest: cannot create temporary directory\n");
        return 1;
    }
    ::chmod(QFile::encodeName(temp.path()).constData(), 0700);
    qputenv("FG_SECRET_KEY_FILE", QFile::encodeName(QDir(temp.path()).filePath(QStringLiteral(".factoryguard.key"))));
    qputenv("FG_TICKET_KEY_FILE", QFile::encodeName(QDir(temp.path()).filePath(QStringLiteral(".factoryguard-ticket.key"))));

    const QString dataDir = QDir(temp.path()).filePath(QStringLiteral("main"));
    DataStore store(dataDir);
    QString error;
    if (!bootstrap(store, dataDir, &error)) {
        std::fprintf(stderr, "phase3prep selftest bootstrap failed: %s\n", error.toUtf8().constData());
        return 1;
    }

    const auto run = [&](const char* name, auto&& test) -> bool {
        gFailure.clear();
        if (!test()) {
            std::fprintf(stderr, "phase3prep selftest [%s] failed: %s\n", name, gFailure.toUtf8().constData());
            return false;
        }
        return true;
    };

    TopologyIds ids;
    if (!run("schema-migration", [&] { return testSchemaAndMigration(store, dataDir); })
        || !run("topology", [&] { return testTopology(store, ids); })
        || !run("connector", [&] { return testConnector(store, ids); })
        || !run("situation-events", [&] { return testSituationEvents(store, ids); })
        || !run("user-management", [&] { return testUserManagement(store); })
        || !run("incident-assist", [&] { return testIncidentAssist(store); })
        || !run("export-import", [&] { return testExportImport(store, temp.path(), ids); })) {
        return 1;
    }
    std::puts("fg-data phase3prep selftest passed");
    return 0;
}

#include "data_store.h"
#include "topology_internal.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>

using namespace factoryguard::data_internal::topology;


QJsonObject DataStore::methodTopologyGraph(const QString& method, const QJsonObject& p,
                                            ProjectError& e) {
    if (method == QStringLiteral("topology.graph.query")
        || method == QStringLiteral("topology.node.upsert")
        || method == QStringLiteral("topology.node.update")
        || method == QStringLiteral("topology.layout.save")) {
        return methodTopologyGraphNodes(method, p, e);
    }
    if (method == QStringLiteral("topology.edge.upsert")
        || method == QStringLiteral("topology.edge.delete")
        || method == QStringLiteral("topology.scenario.upsert")
        || method == QStringLiteral("topology.scenario.disable")
        || method == QStringLiteral("topology.scenario_link.upsert")
        || method == QStringLiteral("topology.scenario_link.delete")) {
        return methodTopologyEdgesScenarios(method, p, e);
    }
    if (method == QStringLiteral("topology.node.preview")) {
        return methodTopologyPreview(method, p, e);
    }
    if (method == QStringLiteral("topology.export")
        || method == QStringLiteral("topology.import")) {
        return methodTopologyTransfer(method, p, e);
    }
    topoError(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown topology method"));
    return {};
}

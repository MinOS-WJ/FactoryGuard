#include "core_server.h"
#include "core_route_internal.h"
#include "fg_core.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QUrlQuery>

namespace factoryguard::core {
using namespace internal;

QHttpServerResponse CoreServer::sites(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("topology.sites"));
}

QHttpServerResponse CoreServer::channels(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("topology.channels"), {},
                    QStringLiteral("media.preview.view"));
}

QHttpServerResponse CoreServer::devices(const QHttpServerRequest& request) {
    return dataRead(request, QStringLiteral("topology.devices"), {},
                    QStringLiteral("device.view"));
}

QHttpServerResponse CoreServer::discoverDevices(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("device.manage"));

        QJsonObject discovered = callDiscovery(QStringLiteral("source.discover")).result;
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject managed = callData(QStringLiteral("topology.devices"),
                                              QJsonObject{{"requesterUserId", requesterId}}).result;
        QHash<QString, QString> managedByExternalId;
        for (const QJsonValue& value : managed.value(QStringLiteral("devices")).toArray()) {
            const QJsonObject device = value.toObject();
            const QString externalId = device.value(QStringLiteral("externalId")).toString();
            if (!externalId.isEmpty()) {
                managedByExternalId.insert(externalId, device.value(QStringLiteral("id")).toString());
            }
        }

        QJsonArray devices = discovered.value(QStringLiteral("sources")).toArray();
        for (qsizetype index = 0; index < devices.size(); ++index) {
            QJsonObject device = devices.at(index).toObject();
            const QString managedId = managedByExternalId.value(
                device.value(QStringLiteral("externalId")).toString());
            device.insert(QStringLiteral("managed"), !managedId.isEmpty());
            device.insert(QStringLiteral("managedDeviceId"), managedId);
            devices.replace(index, device);
        }
        discovered.insert(QStringLiteral("sources"), devices);
        discovered.insert(QStringLiteral("devices"), devices);
        return jsonResponse(discovered);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::importDevices(const QHttpServerRequest& request) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        const QJsonObject body = parseJsonObject(request);
        const QString siteId = body.value(QStringLiteral("siteId")).toString().trimmed();
        const QJsonArray devices = body.value(QStringLiteral("devices")).toArray();
        if (siteId.isEmpty() || devices.isEmpty() || devices.size() > 200) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "siteId and a non-empty devices array are required"};
        }
        requirePermission(context, QStringLiteral("device.manage"), siteId);
        requirePermission(context, QStringLiteral("channel.manage"), siteId);

        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        QJsonArray imported;
        for (const QJsonValue& value : devices) {
            if (!value.isObject()) {
                throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                                  "each imported device must be an object"};
            }
            const QJsonObject candidate = value.toObject();
            const QString externalId = candidate.value(QStringLiteral("externalId")).toString().trimmed();
            const QString name = candidate.value(QStringLiteral("name")).toString().trimmed();
            const QString sourceRef = candidate.value(QStringLiteral("sourceRef")).toString().trimmed();
            if (externalId.isEmpty() || name.isEmpty()) {
                throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                                  "externalId and name are required"};
            }
            if (sourceRef.isEmpty()) {
                throw HttpFailure{QHttpServerResponse::StatusCode::Conflict, "CONFLICT",
                                  "device has no media source"};
            }

            const QString channelName = candidate.value(QStringLiteral("channelName")).toString().trimmed();
            QJsonObject params{
                {"requesterUserId", requesterId},
                {"siteId", siteId},
                {"externalId", externalId},
                {"name", name},
                {"protocol", candidate.value(QStringLiteral("protocol")).toString(QStringLiteral("ONVIF"))},
                {"manufacturer", candidate.value(QStringLiteral("manufacturer")).toString()},
                {"model", candidate.value(QStringLiteral("model")).toString()},
                {"address", candidate.value(QStringLiteral("address")).toString()},
                {"port", candidate.value(QStringLiteral("port")).toInt()},
                {"sourceRef", sourceRef},
                {"channelName", channelName.isEmpty() ? name : channelName},
                {"channelCode", candidate.value(QStringLiteral("channelCode")).toString(QStringLiteral("main"))},
                {"healthStatus", candidate.value(QStringLiteral("healthStatus")).toString(QStringLiteral("ONLINE"))}
            };
            imported.append(callData(QStringLiteral("topology.device.upsert"), params).result);
        }
        return jsonResponse(QJsonObject{{"imported", imported}, {"count", imported.size()}});
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::updateDevice(const QHttpServerRequest& request,
                                             const QString& deviceId) {
    try {
        const QJsonObject context = requireSession(request);
        requireCsrf(request);
        requirePermission(context, QStringLiteral("device.manage"));
        if (deviceId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::NotFound, "NOT_FOUND",
                              "device not found"};
        }
        const QJsonObject body = parseJsonObject(request);
        const QString name = body.value(QStringLiteral("name")).toString().trimmed();
        if (name.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "device name is required"};
        }
        const QString requesterId = context.value(QStringLiteral("user")).toObject()
                                        .value(QStringLiteral("id")).toString();
        const QJsonObject params{
            {"requesterUserId", requesterId},
            {"deviceId", deviceId},
            {"name", name},
            {"healthStatus", body.value(QStringLiteral("healthStatus")).toString(QStringLiteral("ONLINE"))},
            {"channelId", body.value(QStringLiteral("channelId")).toString()},
            {"channelName", body.value(QStringLiteral("channelName")).toString()}
        };
        return jsonResponse(callData(QStringLiteral("topology.device.update"), params).result);
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}

QHttpServerResponse CoreServer::ingestEvent(const QHttpServerRequest& request) {
    try {
        const QString actor = authenticateEventRequest(request);
        const QJsonObject body = parseJsonObject(request);
        const QString channelId = body.value(QStringLiteral("channelId")).toString().trimmed();
        if (channelId.isEmpty()) {
            throw HttpFailure{QHttpServerResponse::StatusCode::BadRequest, "BAD_REQUEST",
                              "channelId is required"};
        }

        const QJsonObject candidate = callDiscovery(QStringLiteral("event.candidate"), body).result;
        QJsonObject eventParams = candidate;
        eventParams.insert(QStringLiteral("requesterUserId"), actor);
        eventParams.insert(QStringLiteral("payload"), body.value(QStringLiteral("payload")).toObject());
        eventParams.insert(QStringLiteral("sourceType"),
                           body.value(QStringLiteral("sourceType")).toString(QStringLiteral("simulator")));
        const QJsonObject event = callData(QStringLiteral("event.ingest"), eventParams).result;
        if (!event.value(QStringLiteral("isNew")).toBool()
            && body.contains(QStringLiteral("dedupKey"))) {
            return jsonResponse(QJsonObject{{"event", event}, {"duplicate", true}});
        }

        const QString eventType = candidate.value(QStringLiteral("eventType"))
                                      .toString(QStringLiteral("manual"));
        const QString title = body.contains(QStringLiteral("title"))
            ? body.value(QStringLiteral("title")).toString()
            : titleForEvent(eventType);
        const QString description = body.value(QStringLiteral("description")).toString(
            QStringLiteral("模拟事件 %1").arg(eventType));
        const QJsonObject incident = callData(
            QStringLiteral("incident.create"),
            QJsonObject{{"requesterUserId", actor},
                        {"eventId", event.value(QStringLiteral("eventId"))},
                        {"channelId", candidate.value(QStringLiteral("channelId")).toString(channelId)},
                        {"title", title},
                        {"description", description},
                        {"severity", candidate.value(QStringLiteral("severity")).toString(QStringLiteral("high"))},
                        {"occurredAt", candidate.value(QStringLiteral("effectiveEventTime"))},
                        {"idempotencyKey", candidate.value(QStringLiteral("dedupKey"))}})
                                    .result;

        broadcastEvent(QJsonObject{{"type", QStringLiteral("incident.created")},
                                   {"payload", QJsonObject{{"incidentId", incident.value(QStringLiteral("id"))},
                                                           {"status", incident.value(QStringLiteral("status"))},
                                                           {"severity", incident.value(QStringLiteral("severity"))},
                                                           {"siteId", incident.value(QStringLiteral("siteId"))},
                                                           {"occurredAt", incident.value(QStringLiteral("occurredAt"))}}}});
        return jsonResponse(QJsonObject{{"event", event}, {"incident", incident}});
    } catch (const HttpFailure& failure) {
        return httpFailureResponse(failure);
    } catch (const IpcClientError& error) {
        return ipcErrorResponse(error);
    }
}



} // namespace factoryguard::core

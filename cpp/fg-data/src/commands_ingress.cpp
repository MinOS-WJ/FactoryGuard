#include "data_store.h"
#include "crypto.h"
#include "ingress_internal.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <algorithm>
#include <cmath>

using namespace factoryguard::data_internal::ingress;


QJsonObject DataStore::methodIngress(const QString& method, const QJsonObject& p, ProjectError& e) {
    const QJsonObject headers = p.value(QStringLiteral("authHeaders")).toObject();
    const QString rawBody = p.value(QStringLiteral("rawBody")).toString();
    const QString traceId = traceValue(p);

    if (method == QStringLiteral("ingress.nonce.prune")) {
        sqlite3_stmt* stmt = nullptr;
        if (!prepare(db_, "DELETE FROM ingress_nonce WHERE expires_at<=?", &stmt, nullptr)) {
            ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
            return {};
        }
        sqlite3_bind_text(stmt, 1, ingressNowString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        const int changed = ok ? sqlite3_changes(db_) : 0;
        sqlite3_finalize(stmt);
        if (!ok) {
            ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
            return {};
        }
        return QJsonObject{{QStringLiteral("deleted"), changed}};
    }

    if (method == QStringLiteral("ingress.message.accept") || method == QStringLiteral("ingress.batch.accept")) {
        if (rawBody.toUtf8().size() > kMaxIngressBodyBytes) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("ingress message exceeds 1 MiB"));
            return {};
        }
        const bool batchMode = method == QStringLiteral("ingress.batch.accept");
        QJsonParseError parseError;
        const QJsonDocument rawDocument = QJsonDocument::fromJson(rawBody.toUtf8(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !rawDocument.isObject()) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("invalid ingress JSON"));
            return {};
        }
        if (jsonDepth(rawDocument.object()) > 12) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("ingress JSON exceeds maximum depth"));
            return {};
        }
        IngressIdentity identity;
        ProjectError authError;
        bool sourceKnown = false;
        if (!authenticateIngress(db_, headers, rawBody, p.value(QStringLiteral("remoteAddress")).toString(),
                                 identity, authError, sourceKnown)) {
            const QString nonce = headers.value(QStringLiteral("nonce")).toString();
            if (sourceKnown) {
                updateHealth(db_, identity.sourceId, false, false, true, true, false, 0, 0,
                             authError.code == QStringLiteral("FORBIDDEN") ? QStringLiteral("FORBIDDEN") : QStringLiteral("UNAUTHORIZED"));
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_AUTH"), QStringLiteral("INGRESS"),
                      identity.sourceId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail({}, {}, identity.sourceId, QStringLiteral("REJECTED"), authError.code)).toJson(QJsonDocument::Compact)),
                      traceId);
            }
            Q_UNUSED(nonce);
            e = authError;
            return {};
        }
        const QString rawDigest = headersDigest(headers);
        const QString nonce = headers.value(QStringLiteral("nonce")).toString();
        const int rateLimit = envInt("FG_INGRESS_RATE_LIMIT_PER_MINUTE", kDefaultRateLimitPerMinute, 1, 1000000);
        const int rateWindow = envInt("FG_INGRESS_RATE_WINDOW_SECONDS", 60, 1, 3600);
        const int retention = envInt("FG_INGRESS_REPLAY_RETENTION_SECONDS", kDefaultReplayRetentionSeconds, 0, 86400);
        const QString nonceExpiry = ingressNow().addSecs(envInt("FG_INGRESS_TIME_WINDOW_SECONDS", kDefaultTimeWindowSeconds, 1, 3600) + retention).toString(Qt::ISODateWithMs);
        QElapsedTimer timer;
        timer.start();

        if (!batchMode) {
            if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
                ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                return {};
            }
            const NonceInsertResult nonceResult = insertNonce(db_, identity, nonce, nonceExpiry);
            if (nonceResult == NonceInsertResult::Unavailable) {
                sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
                ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                return {};
            }
            if (nonceResult == NonceInsertResult::Replay) {
                updateHealth(db_, identity.sourceId, false, false, true, true, false, 0, 0, QStringLiteral("NONCE_REPLAY"));
                const bool committed = commitOrRollback(db_);
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_AUTH"), QStringLiteral("INGRESS"),
                      identity.sourceId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail({}, {}, identity.sourceId, QStringLiteral("REJECTED"), QStringLiteral("NONCE_REPLAY"))).toJson(QJsonDocument::Compact)),
                      traceId);
                if (!committed) {
                    ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                    return {};
                }
                ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
                return {};
            }
            if (!allowRateToken(ingressRateWindows_, identity.sourceId, timer, rateLimit, rateWindow)) {
                updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0, QStringLiteral("RATE_LIMITED"));
                const bool committed = commitOrRollback(db_);
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_REJECT"), QStringLiteral("INGRESS"),
                      identity.sourceId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail({}, {}, identity.sourceId, QStringLiteral("REJECTED"), QStringLiteral("RATE_LIMITED"))).toJson(QJsonDocument::Compact)),
                      traceId);
                if (!committed) {
                    ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                    return {};
                }
                ingressErr(e, QStringLiteral("RATE_LIMITED"), QStringLiteral("source rate limit exceeded"), true);
                return {};
            }
            EnvelopeMeta meta;
            ProjectError validationError;
            if (!validateEnvelope(rawDocument.object(), identity, meta, validationError)) {
                updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0, validationError.code);
                const bool committed = commitOrRollback(db_);
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_REJECT"), QStringLiteral("INGRESS"),
                      identity.sourceId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail({}, {}, identity.sourceId, QStringLiteral("REJECTED"), validationError.code)).toJson(QJsonDocument::Compact)),
                      traceId);
                if (!committed) {
                    ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                    return {};
                }
                e = validationError;
                return {};
            }
            const QByteArray rawBytes = rawBody.toUtf8();
            const MessageResult result = acceptValidatedEnvelope(db_, identity, rawDocument.object(), meta,
                                                                   rawBytes, rawDigest, traceId, timer.elapsed());
            if (result.error.isError()) {
                if (!result.healthUpdated) {
                    updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, timer.elapsed(), result.error.code);
                }
                const bool committed = commitOrRollback(db_);
                audit(QStringLiteral("source:") + identity.sourceId,
                      QStringLiteral("INGRESS_REJECT"), QStringLiteral("INGRESS"),
                      result.receiptId.isEmpty() ? meta.messageId : result.receiptId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail(result.receiptId, meta.messageId, identity.sourceId, QStringLiteral("REJECTED"), result.error.code)).toJson(QJsonDocument::Compact)),
                      traceId);
                if (!committed) {
                    ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                    return {};
                }
                e = result.error;
                return {};
            }
            if (result.duplicate) {
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_DUPLICATE"), QStringLiteral("INGRESS"),
                      result.receiptId, QStringLiteral("SUCCESS"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail(result.receiptId, meta.messageId, identity.sourceId, QStringLiteral("DUPLICATE"), {})).toJson(QJsonDocument::Compact)),
                      traceId);
            } else {
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_ACCEPT"), QStringLiteral("INGRESS"),
                      result.receiptId, QStringLiteral("SUCCESS"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail(result.receiptId, meta.messageId, identity.sourceId, QStringLiteral("VALIDATED"), {})).toJson(QJsonDocument::Compact)),
                      traceId);
            }
            if (!commitOrRollback(db_)) {
                ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                return {};
            }
            if (!result.duplicate) {
                ProjectError normalizeError;
                normalizeIngressMessage(result.receiptId, normalizeError);
            }
            QJsonObject receiptRow;
            QJsonObject response = result.response;
            if (loadReceiptRow(db_, result.receiptId, {}, receiptRow)) {
                response.insert(QStringLiteral("processingStatus"), receiptRow.value(QStringLiteral("status")));
                response.insert(QStringLiteral("errorCode"), receiptRow.value(QStringLiteral("errorCode")));
            }
            if (!result.duplicate) {
                emitSituationEvent(rawDocument.object().value(QStringLiteral("siteId")).toString(),
                                   QStringLiteral("INGRESS_MESSAGE_ACCEPTED"), result.receiptId,
                                   QStringLiteral("low"), QStringLiteral("ingress-message-accepted"),
                                   QJsonObject{{QStringLiteral("sourceId"), identity.sourceId},
                                               {QStringLiteral("messageId"), rawDocument.object().value(QStringLiteral("messageId")).toString()},
                                               {QStringLiteral("messageKind"), rawDocument.object().value(QStringLiteral("messageKind")).toString()},
                                               {QStringLiteral("areaId"), rawDocument.object().value(QStringLiteral("areaId")).toString()},
                                               {QStringLiteral("processingStatus"), response.value(QStringLiteral("processingStatus"))}});
            }
            return response;
        }

        QJsonArray messages;
        ProjectError batchError;
        if (!hasBatchShape(rawDocument.object(), messages, batchError)) {
            e = batchError;
            return {};
        }
        if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
            ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
            return {};
        }
        const NonceInsertResult nonceResult = insertNonce(db_, identity, nonce, nonceExpiry);
        if (nonceResult == NonceInsertResult::Unavailable) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
            return {};
        }
        if (nonceResult == NonceInsertResult::Replay) {
            updateHealth(db_, identity.sourceId, false, false, true, true, false, 0, 0, QStringLiteral("NONCE_REPLAY"));
            const bool committed = commitOrRollback(db_);
            audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_AUTH"), QStringLiteral("INGRESS"),
                  identity.sourceId, QStringLiteral("DENIED"),
                  QString::fromUtf8(QJsonDocument(safeAuditDetail({}, {}, identity.sourceId, QStringLiteral("REJECTED"), QStringLiteral("NONCE_REPLAY"))).toJson(QJsonDocument::Compact)),
                  traceId);
            if (!committed) {
                ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
                return {};
            }
            ingressErr(e, QStringLiteral("UNAUTHORIZED"), QStringLiteral("invalid ingress authentication"));
            return {};
        }
        if (!commitOrRollback(db_)) {
            ingressErr(e, QStringLiteral("UNAVAILABLE"), QStringLiteral("ingress storage is unavailable"), true);
            return {};
        }
        QJsonArray results;
        for (qsizetype index = 0; index < messages.size(); ++index) {
            QJsonObject itemResult;
            const QJsonValue itemValue = messages.at(index);
            if (!itemValue.isObject()) {
                itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                         {QStringLiteral("messageId"), QString()},
                                         {QStringLiteral("status"), QStringLiteral("REJECTED")},
                                         {QStringLiteral("errorCode"), QStringLiteral("BAD_REQUEST")}};
                results.append(itemResult);
                updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0, QStringLiteral("BAD_REQUEST"));
                continue;
            }
            const QJsonObject envelope = itemValue.toObject();
            const QString candidateMessageId = envelope.value(QStringLiteral("messageId")).toString();
            const QString safeMessageId = envelope.value(QStringLiteral("messageId")).isString()
                && safeId(candidateMessageId) ? candidateMessageId : QString();
            if (!allowRateToken(ingressRateWindows_, identity.sourceId, timer, rateLimit, rateWindow)) {
                itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                         {QStringLiteral("messageId"), safeMessageId},
                                         {QStringLiteral("status"), QStringLiteral("REJECTED")},
                                         {QStringLiteral("errorCode"), QStringLiteral("RATE_LIMITED")}};
                results.append(itemResult);
                updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0, QStringLiteral("RATE_LIMITED"));
                continue;
            }
            EnvelopeMeta meta;
            ProjectError validationError;
            if (!validateEnvelope(envelope, identity, meta, validationError)) {
                itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                         {QStringLiteral("messageId"), safeMessageId},
                                         {QStringLiteral("status"), QStringLiteral("REJECTED")},
                                         {QStringLiteral("errorCode"), validationError.code}};
                results.append(itemResult);
                updateHealth(db_, identity.sourceId, false, false, validationError.code == QStringLiteral("UNAUTHORIZED"),
                             true, false, 0, 0, validationError.code);
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_REJECT"), QStringLiteral("INGRESS"),
                      meta.messageId.isEmpty() ? identity.sourceId : meta.messageId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail({}, meta.messageId, identity.sourceId, QStringLiteral("REJECTED"), validationError.code)).toJson(QJsonDocument::Compact)),
                      traceId);
                continue;
            }
            if (!exec(db_, "BEGIN IMMEDIATE;", nullptr)) {
                itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                         {QStringLiteral("messageId"), meta.messageId},
                                         {QStringLiteral("status"), QStringLiteral("REJECTED")},
                                         {QStringLiteral("errorCode"), QStringLiteral("UNAVAILABLE")}};
                results.append(itemResult);
                updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0, QStringLiteral("UNAVAILABLE"));
                continue;
            }
            const QByteArray itemBytes = QJsonDocument(envelope).toJson(QJsonDocument::Compact);
            const MessageResult messageResult = acceptValidatedEnvelope(
                db_, identity, envelope, meta, itemBytes, rawDigest, traceId, timer.elapsed());
            if (messageResult.error.isError()) {
                if (!messageResult.healthUpdated) {
                    updateHealth(db_, identity.sourceId, false, false, false, true, false, 0,
                                 timer.elapsed(), messageResult.error.code);
                }
                const bool committed = commitOrRollback(db_);
                itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                         {QStringLiteral("messageId"), meta.messageId},
                                         {QStringLiteral("status"), QStringLiteral("REJECTED")},
                                         {QStringLiteral("errorCode"), committed
                                             ? messageResult.error.code : QStringLiteral("UNAVAILABLE")}};
                if (!committed) {
                    updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0,
                                 QStringLiteral("UNAVAILABLE"));
                }
                audit(QStringLiteral("source:") + identity.sourceId, QStringLiteral("INGRESS_REJECT"), QStringLiteral("INGRESS"),
                      messageResult.receiptId.isEmpty() ? meta.messageId : messageResult.receiptId, QStringLiteral("DENIED"),
                      QString::fromUtf8(QJsonDocument(safeAuditDetail(messageResult.receiptId, meta.messageId, identity.sourceId, QStringLiteral("REJECTED"),
                                                                       committed ? messageResult.error.code : QStringLiteral("UNAVAILABLE"))).toJson(QJsonDocument::Compact)),
                      traceId);
                results.append(itemResult);
                continue;
            }
            if (!commitOrRollback(db_)) {
                itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                         {QStringLiteral("messageId"), meta.messageId},
                                         {QStringLiteral("status"), QStringLiteral("REJECTED")},
                                         {QStringLiteral("errorCode"), QStringLiteral("UNAVAILABLE")}};
                updateHealth(db_, identity.sourceId, false, false, false, true, false, 0, 0,
                             QStringLiteral("UNAVAILABLE"));
                results.append(itemResult);
                continue;
            }
            if (!messageResult.duplicate) {
                ProjectError normalizeError;
                normalizeIngressMessage(messageResult.receiptId, normalizeError);
            }
            QJsonObject receiptRow;
            const bool hasReceiptRow = loadReceiptRow(db_, messageResult.receiptId, {}, receiptRow);
            const QJsonValue processingStatus = hasReceiptRow
                ? receiptRow.value(QStringLiteral("status")) : QJsonValue(QStringLiteral("UNKNOWN"));
            const QJsonValue processingError = hasReceiptRow
                ? receiptRow.value(QStringLiteral("errorCode")) : QJsonValue(QJsonValue::Null);
            itemResult = QJsonObject{{QStringLiteral("index"), static_cast<double>(index)},
                                     {QStringLiteral("messageId"), meta.messageId},
                                     {QStringLiteral("receiptId"), messageResult.receiptId},
                                     {QStringLiteral("status"), messageResult.duplicate ? QStringLiteral("DUPLICATE") : QStringLiteral("ACCEPTED")},
                                     {QStringLiteral("duplicate"), messageResult.duplicate},
                                     {QStringLiteral("processingStatus"), processingStatus},
                                     {QStringLiteral("errorCode"), processingError}};
            results.append(itemResult);
            audit(QStringLiteral("source:") + identity.sourceId,
                  messageResult.duplicate ? QStringLiteral("INGRESS_DUPLICATE") : QStringLiteral("INGRESS_ACCEPT"),
                  QStringLiteral("INGRESS"), messageResult.receiptId, QStringLiteral("SUCCESS"),
                  QString::fromUtf8(QJsonDocument(safeAuditDetail(messageResult.receiptId, meta.messageId, identity.sourceId,
                                                                   messageResult.duplicate ? QStringLiteral("DUPLICATE") : processingStatus.toString(), {})).toJson(QJsonDocument::Compact)),
                  traceId);
            if (!messageResult.duplicate) {
                emitSituationEvent(envelope.value(QStringLiteral("siteId")).toString(),
                                   QStringLiteral("INGRESS_MESSAGE_ACCEPTED"), messageResult.receiptId,
                                   QStringLiteral("low"), QStringLiteral("ingress-batch-item-accepted"),
                                   QJsonObject{{QStringLiteral("sourceId"), identity.sourceId},
                                               {QStringLiteral("messageId"), meta.messageId},
                                               {QStringLiteral("areaId"), envelope.value(QStringLiteral("areaId")).toString()},
                                               {QStringLiteral("processingStatus"), processingStatus}});
            }
        }
        return QJsonObject{{QStringLiteral("results"), results}};
    }

    if (method == QStringLiteral("ingress.receipt.get")) {
        const QString receiptId = p.value(QStringLiteral("receiptId")).toString();
        if (!safeId(receiptId)) {
            ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("receiptId is required"));
            return {};
        }
        QString sourceId;
        if (p.contains(QStringLiteral("requesterUserId"))) {
            const QString requester = p.value(QStringLiteral("requesterUserId")).toString();
            if (!isRoot(requester)) {
                ingressErr(e, QStringLiteral("FORBIDDEN"), QStringLiteral("source credential or root is required"));
                return {};
            }
        } else {
            IngressIdentity identity;
            ProjectError authError;
            bool sourceKnown = false;
            if (!authenticateIngress(db_, headers, {}, p.value(QStringLiteral("remoteAddress")).toString(),
                                     identity, authError, sourceKnown)) {
                e = authError;
                return {};
            }
            sourceId = identity.sourceId;
        }
        QJsonObject row;
        if (!loadReceiptRow(db_, receiptId, sourceId, row)) {
            ingressErr(e, QStringLiteral("NOT_FOUND"), QStringLiteral("receipt not found"));
            return {};
        }
        return row;
    }

    ingressErr(e, QStringLiteral("BAD_REQUEST"), QStringLiteral("unknown ingress method"));
    return {};
}

#include "data_store.h"
#include "crypto.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QUrl>
#include <string>

namespace {
void nerr(ProjectError& e,const QString& code,const QString& message,bool retryable=false){
    e.code=code;e.message=message;e.retryable=retryable;
}
bool boundedText(const QString& value,int maxLength,bool required=true){
    return value.size()<=maxLength&&(!required||!value.trimmed().isEmpty())&&!value.contains(QChar::Null);
}
bool notificationId(const QString& value,int maxLength=128){
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9:._-]{1,128}$"));
    return !value.isEmpty()&&value.size()<=maxLength&&pattern.match(value).hasMatch();
}
bool contentHash(const QString& value){
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{64}$"));
    return pattern.match(value).hasMatch();
}
bool emailAddress(const QString& value){
    if(value.size()>254||value.contains('\r')||value.contains('\n')||value.count('@')!=1)return false;
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9.!#$%&'*+/=?^_`{|}~-]+@[A-Za-z0-9](?:[A-Za-z0-9.-]{0,251}[A-Za-z0-9])?\\.[A-Za-z]{2,63}$"));
    return pattern.match(value).hasMatch();
}
QString emailDomain(const QString& value){return value.section('@',-1).toLower();}
bool validEndpoint(const QString& value){
    const QUrl url(value);
    const QString scheme=url.scheme().toLower();
    return (scheme==QStringLiteral("smtp")||scheme==QStringLiteral("smtps"))&&!url.host().isEmpty()&&
        !url.host().contains('\r')&&!url.host().contains('\n')&&url.userInfo().isEmpty()&&
        !url.hasQuery()&&!url.hasFragment()&&(url.port()<0||(url.port()>0&&url.port()<=65535));
}
bool equalBytes(const QByteArray& left,const QByteArray& right){
    unsigned char diff=static_cast<unsigned char>(left.size()^right.size());
    const int size=qMax(left.size(),right.size());
    for(int i=0;i<size;++i){
        const unsigned char a=i<left.size()?static_cast<unsigned char>(left.at(i)):0;
        const unsigned char b=i<right.size()?static_cast<unsigned char>(right.at(i)):0;
        diff|=static_cast<unsigned char>(a^b);
    }
    return diff==0;
}
bool normalizeRecipients(const QJsonValue& value,QStringList& output,QSet<QString>& domains,QString& reason){
    if(!value.isArray()){reason=QStringLiteral("recipients must be an array");return false;}
    const QJsonArray array=value.toArray();
    if(array.isEmpty()||array.size()>5){reason=QStringLiteral("recipients must contain 1-5 addresses");return false;}
    QSet<QString> seen;
    for(const auto& raw:array){
        if(!raw.isString()){reason=QStringLiteral("recipients must contain strings");return false;}
        const QString address=raw.toString().trimmed();
        if(!emailAddress(address)){reason=QStringLiteral("recipient address is invalid");return false;}
        const QString key=address.toLower();
        if(seen.contains(key))continue;
        seen.insert(key);output.append(address);domains.insert(emailDomain(address));
    }
    if(output.isEmpty()){reason=QStringLiteral("recipients must contain unique addresses");return false;}
    return true;
}
bool normalizeDomains(const QJsonValue& value,QStringList& output,QString& reason){
    if(!value.isArray()){reason=QStringLiteral("recipientDomains must be an array");return false;}
    const QJsonArray array=value.toArray();
    if(array.isEmpty()||array.size()>32){reason=QStringLiteral("recipientDomains must contain 1-32 domains");return false;}
    static const QRegularExpression domainPattern(QStringLiteral("^[a-z0-9](?:[a-z0-9.-]{0,251}[a-z0-9])?\\.[a-z]{2,63}$"));
    QSet<QString> seen;
    for(const auto& raw:array){
        if(!raw.isString()){reason=QStringLiteral("recipientDomains must contain strings");return false;}
        const QString domain=raw.toString().trimmed().toLower();
        if(!domainPattern.match(domain).hasMatch()){reason=QStringLiteral("recipient domain is invalid");return false;}
        if(seen.contains(domain))continue;
        seen.insert(domain);output.append(domain);
    }
    return true;
}
bool validReview(const QJsonValue& value,QString& reason){
    if(!value.isObject()){reason=QStringLiteral("review must be an object");return false;}
    const QJsonObject review=value.toObject();
    const QSet<QString> keys={QStringLiteral("status"),QStringLiteral("validator"),QStringLiteral("findings")};
    if(review.size()!=keys.size()){reason=QStringLiteral("review fields are invalid");return false;}
    for(auto it=review.begin();it!=review.end();++it)if(!keys.contains(it.key())){reason=QStringLiteral("review fields are invalid");return false;}
    if(review.value("validator").toString()!=QStringLiteral("agent-outbound/v1")||review.value("status").toString()!=QStringLiteral("PASSED")){
        reason=QStringLiteral("review did not pass the outbound validator");return false;
    }
    if(!review.value("findings").isArray()||review.value("findings").toArray().isEmpty()||review.value("findings").toArray().size()>32){
        reason=QStringLiteral("review findings are invalid");return false;
    }
    for(const auto& raw:review.value("findings").toArray()){
        if(!raw.isObject()){reason=QStringLiteral("review findings are invalid");return false;}
        const QJsonObject finding=raw.toObject();
        const QSet<QString> findingKeys={QStringLiteral("code"),QStringLiteral("severity"),QStringLiteral("message")};
        if(finding.size()!=findingKeys.size()){reason=QStringLiteral("review findings are invalid");return false;}
        for(auto it=finding.begin();it!=finding.end();++it)if(!findingKeys.contains(it.key())){reason=QStringLiteral("review findings are invalid");return false;}
        const QString severity=finding.value("severity").toString();
        if(!notificationId(finding.value("code").toString(),80)||
           (severity!=QStringLiteral("info")&&severity!=QStringLiteral("warning"))||
           !boundedText(finding.value("message").toString(),240)){
            reason=QStringLiteral("review findings are invalid");return false;
        }
    }
    return true;
}
QJsonObject draftProjection(sqlite3_stmt* s,int offset,bool includeBody){
    QJsonObject out{
        {"draftId",QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(s,offset+0)))},
        {"reportId",QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(s,offset+1)))},
        {"siteId",QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(s,offset+2)))},
        {"templateId",QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(s,offset+3)))},
        {"recipients",QJsonDocument::fromJson(QByteArray::fromStdString(std::string(reinterpret_cast<const char*>(sqlite3_column_text(s,offset+4))))).array()},
        {"subject",QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(s,offset+5)))},
        {"contentHash",QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(s,offset+7)))},
        {"review",QJsonDocument::fromJson(QByteArray::fromStdString(std::string(reinterpret_cast<const char*>(sqlite3_column_text(s,offset+8))))).object()},
        {"status",QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(s,offset+9)))},
        {"createdAt",QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(s,offset+10)))},
        {"expiresAt",QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(s,offset+11)))}
    };
    if(includeBody)out.insert("body",QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(s,offset+6))));
    const auto* outbox=sqlite3_column_text(s,offset+12);
    out.insert("outboxId",outbox?QJsonValue(QString::fromUtf8(reinterpret_cast<const char*>(outbox))):QJsonValue(QJsonValue::Null));
    return out;
}
}

QJsonObject DataStore::methodNotification(const QString& method,const QJsonObject& p,ProjectError& e){
    if(method==QStringLiteral("notification.smtp.config.set")){
        const QString requester=p.value("requesterUserId").toString();
        if(!isRoot(requester)){nerr(e,"FORBIDDEN","root only");return {};}
        const QString endpoint=p.value("endpoint").toString().trimmed();
        const QString from=p.value("from").toString().trimmed();
        const QString username=p.value("username").toString();
        const QString password=p.value("password").toString();
        const int timeoutSeconds=p.value("timeoutSeconds").toInt(15);
        if(!validEndpoint(endpoint)||!emailAddress(from)||username.size()>320||username.contains('\r')||username.contains('\n')||
           password.size()>4096||timeoutSeconds<5||timeoutSeconds>120){
            nerr(e,"BAD_REQUEST","invalid SMTP configuration");return {};
        }
        QString reason;QStringList domains;if(!normalizeDomains(p.value("recipientDomains"),domains,reason)){nerr(e,"BAD_REQUEST",reason);return {};}
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"SELECT password_cipher FROM notification_smtp_config WHERE id='default'",&s,nullptr)){nerr(e,"INTERNAL","SMTP configuration query failed");return {};}
        QByteArray cipher;
        if(sqlite3_step(s)==SQLITE_ROW){const auto* blob=static_cast<const char*>(sqlite3_column_blob(s,0));const int size=sqlite3_column_bytes(s,0);cipher=QByteArray(blob,size);}
        sqlite3_finalize(s);
        if(!password.isEmpty()){
            cipher=fgSecretProtect(password.toUtf8());if(cipher.isEmpty()){nerr(e,"INTERNAL","SMTP credential encryption failed");return {};}
        }else if(!username.isEmpty()&&cipher.isEmpty()){
            nerr(e,"BAD_REQUEST","password is required when SMTP username is set");return {};
        }
        if(username.isEmpty()&&password.isEmpty())cipher.clear();
        static const QString sql=QStringLiteral(
            "INSERT INTO notification_smtp_config(id,endpoint,from_address,username,password_cipher,recipient_domains_json,timeout_seconds,enabled,updated_at) "
            "VALUES('default',?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET endpoint=excluded.endpoint,from_address=excluded.from_address,"
            "username=excluded.username,password_cipher=excluded.password_cipher,recipient_domains_json=excluded.recipient_domains_json,"
            "timeout_seconds=excluded.timeout_seconds,enabled=excluded.enabled,updated_at=excluded.updated_at");
        if(!prepare(db_,sql,&s,nullptr)){nerr(e,"INTERNAL","SMTP configuration write failed");return {};}
        const QByteArray domainsJson=QJsonDocument(QJsonArray::fromStringList(domains)).toJson(QJsonDocument::Compact);
        sqlite3_bind_text(s,1,endpoint.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,2,from.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,3,username.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(cipher.isEmpty())sqlite3_bind_blob(s,4,"",0,SQLITE_TRANSIENT);else sqlite3_bind_blob(s,4,cipher.constData(),cipher.size(),SQLITE_TRANSIENT);
        sqlite3_bind_text(s,5,domainsJson.constData(),domainsJson.size(),SQLITE_TRANSIENT);
        sqlite3_bind_int(s,6,timeoutSeconds);
        sqlite3_bind_int(s,7,p.value("enabled").toBool(true)?1:0);
        const QString ts=now();sqlite3_bind_text(s,8,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        const bool ok=sqlite3_step(s)==SQLITE_DONE;sqlite3_finalize(s);
        if(!ok){nerr(e,"INTERNAL","SMTP configuration write failed");return {};}
        audit(requester,"SMTP_CONFIG_UPDATE","INTEGRATION","smtp","SUCCESS",endpoint);
        return QJsonObject{{"updated",true},{"enabled",p.value("enabled").toBool(true)},{"recipientDomains",QJsonArray::fromStringList(domains)},{"hasPassword",!cipher.isEmpty()}};
    }
    if(method==QStringLiteral("notification.smtp.config.get")){
        const QString requester=p.value("requesterUserId").toString();
        if(!authorize(requester,QStringLiteral("integration.smtp.send"),QString(),e))return {};
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"SELECT endpoint,from_address,username,length(password_cipher),recipient_domains_json,timeout_seconds,enabled,updated_at FROM notification_smtp_config WHERE id='default'",&s,nullptr)){
            nerr(e,"INTERNAL","SMTP configuration query failed");return {};
        }
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);return QJsonObject{{"configured",false},{"enabled",false}};}
        const QJsonObject result{{"configured",true},{"endpoint",text(s,0)},{"from",text(s,1)},{"username",text(s,2)},
            {"hasPassword",integer(s,3)>0},{"recipientDomains",QJsonDocument::fromJson(text(s,4).toUtf8()).array()},
            {"timeoutSeconds",static_cast<int>(integer(s,5))},{"enabled",integer(s,6)==1},{"updatedAt",text(s,7)}};
        sqlite3_finalize(s);return result;
    }
    if(method==QStringLiteral("notification.draft.create")){
        const QString requester=p.value("requesterUserId").toString(),reportId=p.value("reportId").toString();
        const QString templateId=p.value("templateId").toString(),subject=p.value("subject").toString(),body=p.value("body").toString();
        const QString hash=p.value("contentHash").toString(),key=p.value("idempotencyKey").toString();
        if(!notificationId(requester)||!notificationId(reportId)){nerr(e,"BAD_REQUEST","invalid requester or reportId");return {};}
        if(templateId!=QStringLiteral("situation-email/v1")){nerr(e,"BAD_REQUEST","unsupported notification template");return {};}
        if(!boundedText(subject,200)||subject.contains('\r')||subject.contains('\n')||!boundedText(body,20000)||!contentHash(hash)){
            nerr(e,"BAD_REQUEST","invalid notification content");return {};
        }
        if(!key.isEmpty()&&!notificationId(key)){nerr(e,"BAD_REQUEST","invalid idempotencyKey");return {};}
        QString reason;QStringList recipients;QSet<QString> recipientDomains;
        if(!normalizeRecipients(p.value("recipients"),recipients,recipientDomains,reason)){nerr(e,"BAD_REQUEST",reason);return {};}
        if(!validReview(p.value("review"),reason)){nerr(e,"BAD_REQUEST",reason);return {};}
        sqlite3_stmt* s=nullptr;
        if(!prepare(agentDb_,"SELECT site_id,status FROM agent_report_v2 WHERE id=?",&s,nullptr)){nerr(e,"INTERNAL","report lookup failed");return {};}
        sqlite3_bind_text(s,1,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);nerr(e,"NOT_FOUND","report not found");return {};}
        const QString siteId=text(s,0),reportStatus=text(s,1);sqlite3_finalize(s);
        if(reportStatus!=QStringLiteral("PUBLISHED")){nerr(e,"CONFLICT","report is not published");return {};}
        if(!authorize(requester,"agent.report.view",siteId,e)||!authorize(requester,"agent.notification.draft",siteId,e))return {};
        if(!prepare(db_,"SELECT recipient_domains_json,enabled FROM notification_smtp_config WHERE id='default'",&s,nullptr)){nerr(e,"INTERNAL","SMTP allow-list query failed");return {};}
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);nerr(e,"CONFLICT","SMTP is not configured");return {};}
        const QString configuredDomainsJson=text(s,0);const bool enabled=integer(s,1)==1;sqlite3_finalize(s);
        if(!enabled){nerr(e,"CONFLICT","SMTP is disabled");return {};}
        QSet<QString> allowedDomains;
        for(const auto& raw:QJsonDocument::fromJson(configuredDomainsJson.toUtf8()).array())allowedDomains.insert(raw.toString().toLower());
        for(const QString& domain:recipientDomains)if(!allowedDomains.contains(domain)){nerr(e,"BAD_REQUEST","recipient domain is not allowed");return {};}
        QByteArray randomToken;if(!fgRandomBytes(randomToken,32)){nerr(e,"INTERNAL","confirmation token generation failed");return {};}
        const QString token=QString::fromLatin1(randomToken.toBase64(QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals));
        const QString id=newId(),ts=now(),expires=QDateTime::currentDateTimeUtc().addSecs(600).toString(Qt::ISODateWithMs);
        const QByteArray recipientsJson=QJsonDocument(QJsonArray::fromStringList(recipients)).toJson(QJsonDocument::Compact);
        const QByteArray reviewJson=QJsonDocument(p.value("review").toObject()).toJson(QJsonDocument::Compact);
        if(!prepare(db_,"INSERT INTO notification_draft(id,requester_user_id,site_id,report_id,template_id,recipients_json,subject,body,content_hash,review_json,confirmation_token_hash,status,created_at,expires_at) VALUES(?,?,?,?,?,?,?,?,?,?,?,'DRAFT',?,?)",&s,nullptr)){
            nerr(e,"INTERNAL","notification draft insert failed");return {};
        }
        sqlite3_bind_text(s,1,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,3,siteId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,5,templateId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,recipientsJson.constData(),recipientsJson.size(),SQLITE_TRANSIENT);
        sqlite3_bind_text(s,7,subject.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,8,body.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,9,hash.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,10,reviewJson.constData(),reviewJson.size(),SQLITE_TRANSIENT);
        sqlite3_bind_text(s,11,hashToken(token).toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,12,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,13,expires.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        const bool ok=sqlite3_step(s)==SQLITE_DONE;sqlite3_finalize(s);
        if(!ok){nerr(e,"INTERNAL","notification draft insert failed");return {};}
        audit(requester,"NOTIFICATION_DRAFT_CREATE","NOTIFICATION_DRAFT",id,"SUCCESS",hash);
        return QJsonObject{{"draftId",id},{"status","DRAFT"},{"contentHash",hash},{"expiresAt",expires},{"confirmationToken",token}};
    }
    if(method==QStringLiteral("notification.draft.get")){
        const QString requester=p.value("requesterUserId").toString(),id=p.value("draftId").toString();
        if(!notificationId(requester)||!notificationId(id)){nerr(e,"BAD_REQUEST","invalid requester or draftId");return {};}
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"SELECT id,report_id,site_id,template_id,recipients_json,subject,body,content_hash,review_json,status,created_at,expires_at,outbox_id,requester_user_id FROM notification_draft WHERE id=?",&s,nullptr)){
            nerr(e,"INTERNAL","notification draft query failed");return {};
        }
        sqlite3_bind_text(s,1,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);nerr(e,"NOT_FOUND","notification draft not found");return {};}
        const QString siteId=text(s,2),owner=text(s,13);
        if(!authorize(requester,"agent.notification.draft",siteId,e)||(!isRoot(requester)&&requester!=owner)){
            sqlite3_finalize(s);if(!e.isError())nerr(e,"NOT_FOUND","notification draft not found");return {};
        }
        QJsonObject out=draftProjection(s,0,true);sqlite3_finalize(s);return out;
    }
    if(method==QStringLiteral("notification.confirm")){
        const QString requester=p.value("requesterUserId").toString(),id=p.value("draftId").toString();
        const QString hash=p.value("contentHash").toString(),token=p.value("confirmationToken").toString();
        const QString key=p.value("idempotencyKey").toString();
        if(!notificationId(requester)||!notificationId(id)||!contentHash(hash)||!notificationId(token)||!notificationId(key)||key.size()<8){
            nerr(e,"BAD_REQUEST","invalid confirmation fields");return {};
        }
        if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){nerr(e,"INTERNAL","notification confirmation transaction failed");return {};}
        auto rollback=[&](){exec(db_,"ROLLBACK;",nullptr);};
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"SELECT requester_user_id,site_id,content_hash,confirmation_token_hash,status,expires_at,outbox_id FROM notification_draft WHERE id=?",&s,nullptr)){
            rollback();nerr(e,"INTERNAL","notification draft query failed");return {};
        }
        sqlite3_bind_text(s,1,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);rollback();nerr(e,"NOT_FOUND","notification draft not found");return {};}
        const QString owner=text(s,0),siteId=text(s,1),storedHash=text(s,2),storedTokenHash=text(s,3),status=text(s,4),expiresAt=text(s,5);
        sqlite3_finalize(s);
        if(!authorize(requester,"agent.report.view",siteId,e)||!authorize(requester,"agent.notification.send",siteId,e)||
           !authorize(requester,"integration.smtp.send",siteId,e)){rollback();return {};}
        if(!isRoot(requester)&&requester!=owner){rollback();nerr(e,"NOT_FOUND","notification draft not found");return {};}
        if(status!=QStringLiteral("DRAFT")){rollback();nerr(e,"CONFLICT","notification draft is not confirmable");return {};}
        const QDateTime expiry=QDateTime::fromString(expiresAt,Qt::ISODateWithMs);
        if(!expiry.isValid()||expiry<=QDateTime::currentDateTimeUtc()){rollback();nerr(e,"CONFLICT","notification confirmation has expired");return {};}
        if(storedHash!=hash||!equalBytes(storedTokenHash.toLatin1(),hashToken(token).toLatin1())){
            rollback();nerr(e,"FORBIDDEN","notification confirmation does not match");return {};
        }
        const QString outboxId=newId(),ts=now();
        const QByteArray payload=QJsonDocument(QJsonObject{{"draftId",id}}).toJson(QJsonDocument::Compact);
        if(!prepare(db_,"INSERT INTO outbox_message(id,topic,aggregate_type,aggregate_id,payload,idempotency_key,status,attempts,next_retry_at,created_at) VALUES(?,'notification.send','NOTIFICATION_DRAFT',?,?,?,'PENDING',0,?,?)",&s,nullptr)){
            rollback();nerr(e,"INTERNAL","notification enqueue failed");return {};
        }
        sqlite3_bind_text(s,1,outboxId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,3,payload.constData(),payload.size(),SQLITE_TRANSIENT);sqlite3_bind_text(s,4,key.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,5,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);rollback();nerr(e,"CONFLICT","notification enqueue idempotency key was already used");return {};}sqlite3_finalize(s);
        if(!prepare(db_,"UPDATE notification_draft SET status='CONFIRMED',confirmation_token_hash='',outbox_id=? WHERE id=? AND status='DRAFT'",&s,nullptr)){
            rollback();nerr(e,"INTERNAL","notification state transition failed");return {};
        }
        sqlite3_bind_text(s,1,outboxId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_DONE||sqlite3_changes(db_)!=1){sqlite3_finalize(s);rollback();nerr(e,"CONFLICT","notification state changed concurrently");return {};}sqlite3_finalize(s);
        if(!exec(db_,"COMMIT;",nullptr)){nerr(e,"INTERNAL","notification confirmation commit failed");return {};}
        audit(requester,"NOTIFICATION_CONFIRM","NOTIFICATION_DRAFT",id,"SUCCESS",hash);
        return QJsonObject{{"draftId",id},{"status","CONFIRMED"},{"queued",true},{"outboxId",outboxId},{"contentHash",hash}};
    }
    if(method==QStringLiteral("notification.delivery.get")){
        const QString outboxId=p.value("outboxId").toString();
        if(!notificationId(outboxId)){nerr(e,"BAD_REQUEST","invalid outboxId");return {};}
        sqlite3_stmt* s=nullptr;
        static const QString sql=QStringLiteral(
            "SELECT d.id,d.report_id,d.site_id,d.template_id,d.recipients_json,d.subject,d.body,d.content_hash,d.review_json,d.status,d.created_at,d.expires_at,d.outbox_id,"
            "c.endpoint,c.from_address,c.username,c.password_cipher,c.timeout_seconds "
            "FROM outbox_message o JOIN notification_draft d ON d.id=o.aggregate_id AND d.outbox_id=o.id "
            "JOIN notification_smtp_config c ON c.id='default' WHERE o.id=? AND o.topic='notification.send' AND o.status='CLAIMED' "
            "AND d.status IN ('CONFIRMED','SENDING') AND c.enabled=1");
        if(!prepare(db_,sql,&s,nullptr)){nerr(e,"INTERNAL","notification delivery query failed");return {};}
        sqlite3_bind_text(s,1,outboxId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);nerr(e,"NOT_FOUND","claimed notification delivery not found");return {};}
        QJsonObject out=draftProjection(s,0,true);
        const QString draftId=out.value("draftId").toString();
        const auto* cipherPtr=static_cast<const char*>(sqlite3_column_blob(s,16));const int cipherSize=sqlite3_column_bytes(s,16);
        const QByteArray password=fgSecretUnprotect(QByteArray(cipherPtr,cipherSize));
        if(cipherSize>0&&password.isEmpty()){sqlite3_finalize(s);nerr(e,"INTERNAL","SMTP credential decryption failed");return {};}
        out.insert("outboxId",outboxId);
        out.insert("smtp",QJsonObject{{"endpoint",text(s,13)},{"from",text(s,14)},{"username",text(s,15)},
            {"password",QString::fromUtf8(password)},{"timeoutSeconds",static_cast<int>(integer(s,17))}});
        sqlite3_finalize(s);
        if(!prepare(db_,"UPDATE notification_draft SET status='SENDING' WHERE id=? AND status='CONFIRMED'",&s,nullptr)){nerr(e,"INTERNAL","notification state update failed");return {};}
        sqlite3_bind_text(s,1,draftId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_DONE||sqlite3_changes(db_)!=1){
            sqlite3_finalize(s);nerr(e,"CONFLICT","notification state changed concurrently");return {};
        }
        sqlite3_finalize(s);
        return out;
    }
    if(method==QStringLiteral("notification.delivery.complete")){
        const QString outboxId=p.value("outboxId").toString(),status=p.value("status").toString();
        const QString errorCode=p.value("errorCode").toString(),errorDetail=p.value("errorDetail").toString();
        if(!notificationId(outboxId)||(status!=QStringLiteral("SENT")&&status!=QStringLiteral("FAILED"))||
           (status==QStringLiteral("FAILED")&&!notificationId(errorCode))||errorDetail.size()>1000){
            nerr(e,"BAD_REQUEST","invalid delivery completion");return {};
        }
        if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){nerr(e,"INTERNAL","delivery completion transaction failed");return {};}
        auto rollback=[&](){exec(db_,"ROLLBACK;",nullptr);};
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"SELECT o.status,o.topic,o.aggregate_id,d.status,d.outbox_id FROM outbox_message o LEFT JOIN notification_draft d ON d.id=o.aggregate_id WHERE o.id=?",&s,nullptr)){
            rollback();nerr(e,"INTERNAL","delivery lookup failed");return {};
        }
        sqlite3_bind_text(s,1,outboxId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);rollback();nerr(e,"NOT_FOUND","delivery not found");return {};}
        const QString outboxStatus=text(s,0),topic=text(s,1),draftId=text(s,2),draftStatus=text(s,3),linkedOutbox=text(s,4);sqlite3_finalize(s);
        if(outboxStatus!=QStringLiteral("CLAIMED")||topic!=QStringLiteral("notification.send")||linkedOutbox!=outboxId||
           (draftStatus!=QStringLiteral("SENDING")&&draftStatus!=QStringLiteral("CONFIRMED"))){
            rollback();nerr(e,"CONFLICT","delivery is not claimable for completion");return {};
        }
        const QString ts=now();
        if(!prepare(db_,"UPDATE outbox_message SET status=?,last_error=?,sent_at=CASE WHEN ?='SENT' THEN ? ELSE sent_at END WHERE id=? AND status='CLAIMED'",&s,nullptr)){
            rollback();nerr(e,"INTERNAL","outbox completion failed");return {};
        }
        const QString workerError=status==QStringLiteral("FAILED")?errorCode+":"+errorDetail:QString();
        sqlite3_bind_text(s,1,status.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,workerError.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,3,status.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,5,outboxId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_DONE||sqlite3_changes(db_)!=1){sqlite3_finalize(s);rollback();nerr(e,"CONFLICT","outbox state changed concurrently");return {};}sqlite3_finalize(s);
        if(!prepare(db_,"UPDATE notification_draft SET status=?,sent_at=CASE WHEN ?='SENT' THEN ? ELSE sent_at END,failure_code=?,failure_detail=? WHERE id=? AND status IN ('SENDING','CONFIRMED')",&s,nullptr)){
            rollback();nerr(e,"INTERNAL","notification completion failed");return {};
        }
        sqlite3_bind_text(s,1,status.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,status.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,3,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,4,status==QStringLiteral("FAILED")?errorCode.toUtf8().constData():"",-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,5,status==QStringLiteral("FAILED")?errorDetail.toUtf8().constData():"",-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,6,draftId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_DONE||sqlite3_changes(db_)!=1){sqlite3_finalize(s);rollback();nerr(e,"CONFLICT","notification state changed concurrently");return {};}sqlite3_finalize(s);
        if(!exec(db_,"COMMIT;",nullptr)){nerr(e,"INTERNAL","delivery completion commit failed");return {};}
        audit({},"NOTIFICATION_DELIVERY","NOTIFICATION_DRAFT",draftId,status,status==QStringLiteral("FAILED")?errorCode:QString());
        return QJsonObject{{"completed",true},{"draftId",draftId},{"status",status}};
    }
    nerr(e,"BAD_REQUEST","unknown notification method");return {};
}

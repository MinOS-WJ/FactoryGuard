#include "data_store.h"
#include "crypto.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>

static void berr(ProjectError& e,const QString& c,const QString& m,bool r=false){e.code=c;e.message=m;e.retryable=r;}
static QString channelSite(sqlite3* db,const QString& channelId,QString* name=nullptr){
    sqlite3_stmt* s=nullptr;if(sqlite3_prepare_v2(db,"SELECT s.id,s.name FROM channel c JOIN device d ON d.id=c.device_id JOIN area a ON a.id=d.area_id JOIN site s ON s.id=a.site_id WHERE c.id=?",-1,&s,nullptr)!=SQLITE_OK)return {};
    sqlite3_bind_text(s,1,channelId.toUtf8().constData(),-1,SQLITE_TRANSIENT);QString out;
    if(sqlite3_step(s)==SQLITE_ROW){const auto* v=sqlite3_column_text(s,0);out=v?QString::fromUtf8(reinterpret_cast<const char*>(v)):QString();if(name){const auto* n=sqlite3_column_text(s,1);*name=n?QString::fromUtf8(reinterpret_cast<const char*>(n)):QString();}}
    sqlite3_finalize(s);return out;
}

QJsonObject DataStore::methodEvents(const QString& method,const QJsonObject& p,ProjectError& e){
    if(method!="event.ingest"){berr(e,"BAD_REQUEST","unsupported event method");return {};}
    const QString requester=p.value("requesterUserId").toString();const QString channelId=p.value("channelId").toString();
    if(requester.isEmpty()||channelId.isEmpty()){berr(e,"BAD_REQUEST","requesterUserId and channelId are required");return {};}
    const QString siteId=channelSite(db_,channelId);if(siteId.isEmpty()){berr(e,"NOT_FOUND","channel not found");return {};}
    if(!authorize(requester,"incident.report",siteId,e))return {};
    const QString dedup=p.value("dedupKey").toString().isEmpty()?
        QString("%1:%2:%3:%4").arg(p.value("sourceType").toString("manual"),channelId,p.value("eventType").toString("manual"),now()):p.value("dedupKey").toString();
    sqlite3_stmt* s=nullptr;
    if(!prepare(db_,"SELECT id,effective_event_time,processing_status FROM standard_event WHERE dedup_key=?",&s,nullptr)){berr(e,"INTERNAL","event query failed");return {};}
    sqlite3_bind_text(s,1,dedup.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    if(sqlite3_step(s)==SQLITE_ROW){QJsonObject r{{"eventId",text(s,0)},{"effectiveEventTime",text(s,1)},{"isNew",false},{"dedupKey",dedup}};sqlite3_finalize(s);return r;}sqlite3_finalize(s);
    const QString eventId=newId(),rawId=newId(),received=now();
    const QString occurred=p.value("sourceOccurredAt").toString(received);
    const QString effective=p.value("effectiveEventTime").toString(occurred);
    QString payloadText="{}";const QJsonValue payload=p.value("payload");
    if(payload.isObject()||payload.isArray())payloadText=QString::fromUtf8(QJsonDocument(payload.isObject()?QJsonDocument(payload.toObject()):QJsonDocument(payload.toArray())).toJson(QJsonDocument::Compact));
    if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){berr(e,"INTERNAL","event transaction failed");return {};}
    auto bindText=[&](sqlite3_stmt* st,int i,const QString& v){sqlite3_bind_text(st,i,v.toUtf8().constData(),-1,SQLITE_TRANSIENT);};
    QString q="INSERT INTO raw_event(id,channel_id,source_type,source_id,source_event_id,received_at,payload,processing_status) VALUES(?,?,?,?,?,?,?, 'NORMALIZED')";
    if(!prepare(db_,q,&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);berr(e,"INTERNAL","raw event insert failed");return {};}
    bindText(s,1,rawId);bindText(s,2,channelId);bindText(s,3,p.value("sourceType").toString("manual"));bindText(s,4,p.value("sourceId").toString("simulator"));
    bindText(s,5,p.value("sourceEventId").toString());bindText(s,6,received);bindText(s,7,payloadText);sqlite3_step(s);sqlite3_finalize(s);
    q="INSERT INTO standard_event(id,raw_event_id,channel_id,event_type,severity,raw_code,source_occurred_at,received_at,clock_offset_ms,effective_event_time,dedup_key,correlation_key,payload,schema_version,processing_status) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?, 'NORMALIZED')";
    if(!prepare(db_,q,&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);berr(e,"INTERNAL","standard event insert failed");return {};}
    bindText(s,1,eventId);bindText(s,2,rawId);bindText(s,3,channelId);bindText(s,4,p.value("eventType").toString("manual"));bindText(s,5,p.value("severity").toString("warning"));
    bindText(s,6,p.value("rawCode").toString("simulated"));bindText(s,7,occurred);bindText(s,8,received);sqlite3_bind_int(s,9,p.value("clockOffsetMs").toInt());bindText(s,10,effective);
    bindText(s,11,dedup);bindText(s,12,p.value("correlationKey").toString());bindText(s,13,payloadText);bindText(s,14,"1.0");
    if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);exec(db_,"ROLLBACK;",nullptr);berr(e,"CONFLICT","duplicate event");return {};}sqlite3_finalize(s);
    audit(requester,"EVENT_INGEST","STANDARD_EVENT",eventId,"SUCCESS");
    if(!exec(db_,"COMMIT;",nullptr)){berr(e,"INTERNAL","event commit failed");return {};}
    return QJsonObject{{"eventId",eventId},{"effectiveEventTime",effective},{"isNew",true},{"dedupKey",dedup},{"siteId",siteId}};
}

QJsonObject DataStore::loadIncident(const QString& userId,const QString& incidentId,ProjectError& e,bool includeDetails){
    sqlite3_stmt* s=nullptr;QString q="SELECT i.id,i.incident_no,i.title,i.description,i.status,i.severity,i.assignee_user_id,i.due_at,i.occurred_at,i.version,i.created_at,i.updated_at,s.id,s.name,c.id,c.name FROM incident i JOIN site s ON s.id=i.site_id JOIN channel c ON c.id=i.channel_id WHERE i.id=?";
    if(!prepare(db_,q,&s,nullptr)){berr(e,"INTERNAL","incident query failed");return {};}sqlite3_bind_text(s,1,incidentId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);berr(e,"NOT_FOUND","incident not found");return {};}
    const QString siteId=text(s,12);if(!userInSite(userId,siteId)){sqlite3_finalize(s);berr(e,"NOT_FOUND","incident not found");return {};}
    QJsonObject out{{"id",text(s,0)},{"incidentNo",text(s,1)},{"title",text(s,2)},{"description",text(s,3)},{"status",text(s,4)},{"severity",text(s,5)},{"assigneeUserId",text(s,6)},{"dueAt",text(s,7)},{"occurredAt",text(s,8)},{"version",integer(s,9)},{"createdAt",text(s,10)},{"updatedAt",text(s,11)},{"siteId",siteId},{"siteName",text(s,13)},{"channelId",text(s,14)},{"channelName",text(s,15)}};sqlite3_finalize(s);
    if(!includeDetails)return out;
    QJsonArray actions;if(prepare(db_,"SELECT action_type,actor_user_id,from_status,to_status,note,result,created_at FROM incident_action WHERE incident_id=? ORDER BY created_at",&s,nullptr)){
        sqlite3_bind_text(s,1,incidentId.toUtf8().constData(),-1,SQLITE_TRANSIENT);while(sqlite3_step(s)==SQLITE_ROW)actions.append(QJsonObject{{"actionType",text(s,0)},{"actorUserId",text(s,1)},{"fromStatus",text(s,2)},{"toStatus",text(s,3)},{"note",text(s,4)},{"result",text(s,5)},{"createdAt",text(s,6)}});sqlite3_finalize(s);}
    QJsonArray evidence;if(prepare(db_,"SELECT id,status,sha256,file_size,duration_ms,coverage_ratio,created_at,updated_at FROM evidence_clip WHERE incident_id=? ORDER BY created_at",&s,nullptr)){
        sqlite3_bind_text(s,1,incidentId.toUtf8().constData(),-1,SQLITE_TRANSIENT);while(sqlite3_step(s)==SQLITE_ROW)evidence.append(QJsonObject{{"id",text(s,0)},{"status",text(s,1)},{"sha256",text(s,2)},{"fileSize",integer(s,3)},{"durationMs",integer(s,4)},{"coverageRatio",sqlite3_column_double(s,5)},{"createdAt",text(s,6)},{"updatedAt",text(s,7)}});sqlite3_finalize(s);}
    out["actions"]=actions;out["evidence"]=evidence;return out;
}

QJsonObject DataStore::methodIncidents(const QString& method,const QJsonObject& p,ProjectError& e){
    const QString requester=p.value("requesterUserId").toString();if(requester.isEmpty()){berr(e,"UNAUTHORIZED","requester is required");return {};}
    if(method=="incident.create"){
        const QString eventId=p.value("eventId").toString(),channelId=p.value("channelId").toString();
        if(eventId.isEmpty()||channelId.isEmpty()){berr(e,"BAD_REQUEST","eventId and channelId are required");return {};}
        const QString siteId=channelSite(db_,channelId);if(siteId.isEmpty()){berr(e,"NOT_FOUND","channel not found");return {};}
        if(!authorize(requester,"incident.report",siteId,e))return {};
        QJsonObject prior;const QString ikey=p.value("idempotencyKey").toString();
        if(recoverIdempotent(requester,"incident.create",ikey,prior,e))return prior;
        sqlite3_stmt* s=nullptr;
        if(prepare(db_,"SELECT i.id,i.incident_no,i.status FROM incident i JOIN incident_event ie ON ie.incident_id=i.id WHERE ie.standard_event_id=? LIMIT 1",&s,nullptr)){
            sqlite3_bind_text(s,1,eventId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            if(sqlite3_step(s)==SQLITE_ROW){QJsonObject existing{{"id",text(s,0)},{"incidentNo",text(s,1)},{"status",text(s,2)},{"existing",true}};sqlite3_finalize(s);return existing;}sqlite3_finalize(s);
        }
        const QString incidentId=newId(),evidenceId=newId(),ts=now();
        QString incidentNo;if(prepare(db_,"SELECT COUNT(*)+1 FROM incident WHERE substr(incident_no,1,13)=?",&s,nullptr)){
            const QString prefix="INC-"+QDateTime::currentDateTimeUtc().toString("yyyyMMdd")+"-";sqlite3_bind_text(s,1,prefix.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            int n=1;if(sqlite3_step(s)==SQLITE_ROW)n=sqlite3_column_int(s,0);sqlite3_finalize(s);incidentNo=prefix+QString("%1").arg(n,6,10,QChar('0'));
        }
        const QString severity=p.value("severity").toString("warning");const QString title=p.value("title").toString("安全事件");
        const QString description=p.value("description").toString();const QString occurred=p.value("occurredAt").toString(ts);
        if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){berr(e,"INTERNAL","incident transaction failed");return {};}
        auto bt=[&](sqlite3_stmt* st,int i,const QString& v){sqlite3_bind_text(st,i,v.toUtf8().constData(),-1,SQLITE_TRANSIENT);};
        QString q="INSERT INTO incident(id,incident_no,site_id,channel_id,title,description,status,severity,due_at,occurred_at,version,created_at,updated_at) VALUES(?,?,?,?,?,?,'OPEN',?,?,?,1,?,?)";
        if(!prepare(db_,q,&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);berr(e,"INTERNAL","incident insert failed");return {};}
        const int dueMinutes=severity=="critical"?10:(severity=="high"?30:120);const QString due=QDateTime::currentDateTimeUtc().addSecs(dueMinutes*60).toString(Qt::ISODateWithMs);
        bt(s,1,incidentId);bt(s,2,incidentNo);bt(s,3,siteId);bt(s,4,channelId);bt(s,5,title);bt(s,6,description);bt(s,7,severity);bt(s,8,due);bt(s,9,occurred);bt(s,10,ts);bt(s,11,ts);sqlite3_step(s);sqlite3_finalize(s);
        q="INSERT INTO incident_event(incident_id,standard_event_id,relation_type) VALUES(?,?,'TRIGGER')";if(!prepare(db_,q,&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);berr(e,"INTERNAL","incident event link failed");return {};}
        bt(s,1,incidentId);bt(s,2,eventId);sqlite3_step(s);sqlite3_finalize(s);
        q="INSERT INTO incident_action(id,incident_id,actor_user_id,action_type,from_status,to_status,note,result,created_at) VALUES(?,?,?,'CREATE',NULL,'OPEN',?,?,?)";
        if(!prepare(db_,q,&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);berr(e,"INTERNAL","incident action failed");return {};}
        bt(s,1,newId());bt(s,2,incidentId);bt(s,3,requester);bt(s,4,title);bt(s,5,ts);sqlite3_step(s);sqlite3_finalize(s);
        const QString clipKey=QString("render:%1:%2:%3:%4").arg(incidentId,channelId,occurred,ts);
        q="INSERT INTO evidence_clip(id,incident_id,channel_id,idempotency_key,status,created_at,updated_at) VALUES(?,?,?,?, 'QUEUED',?,?)";
        if(!prepare(db_,q,&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);berr(e,"INTERNAL","evidence task failed");return {};}
        bt(s,1,evidenceId);bt(s,2,incidentId);bt(s,3,channelId);bt(s,4,clipKey);bt(s,5,ts);bt(s,6,ts);sqlite3_step(s);sqlite3_finalize(s);
        q="INSERT OR IGNORE INTO outbox_message(id,topic,aggregate_type,aggregate_id,payload,idempotency_key,status,attempts,next_retry_at,created_at) VALUES(?,'evidence.render','EVIDENCE',?,?,?,'PENDING',0,?,?)";
        if(!prepare(db_,q,&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);berr(e,"INTERNAL","outbox insert failed");return {};}
        const QByteArray pay=QJsonDocument(QJsonObject{{"evidenceId",evidenceId},{"incidentId",incidentId},{"channelId",channelId},{"siteId",siteId},{"occurredAt",occurred}}).toJson(QJsonDocument::Compact);
        bt(s,1,newId());bt(s,2,evidenceId);bt(s,3,QString::fromUtf8(pay));bt(s,4,clipKey);bt(s,5,ts);bt(s,6,ts);sqlite3_step(s);sqlite3_finalize(s);
        audit(requester,"INCIDENT_CREATE","INCIDENT",incidentId,"SUCCESS",incidentNo);
        if(!exec(db_,"COMMIT;",nullptr)){berr(e,"INTERNAL","incident commit failed");return {};}
        emitSituationEvent(siteId,"INCIDENT_CREATED",incidentId,severity,"incident-created",QJsonObject{{"incidentNo",incidentNo},{"title",title},{"channelId",channelId}});
        QJsonObject result{{"id",incidentId},{"incidentNo",incidentNo},{"status","OPEN"},{"severity",severity},{"title",title},{"siteId",siteId},{"channelId",channelId},{"occurredAt",occurred},{"evidence",QJsonObject{{"id",evidenceId},{"status","QUEUED"}}}};
        saveIdempotent(requester,"incident.create",ikey,result);return result;
    }
    if(method=="incident.list"){
        if(!authorize(requester,"incident.view","",e))return {};
        QString q="SELECT i.id,i.incident_no,i.title,i.status,i.severity,i.occurred_at,i.assignee_user_id,s.id,s.name,c.name FROM incident i JOIN site s ON s.id=i.site_id JOIN channel c ON c.id=i.channel_id";
        if(!isRoot(requester))q+=" JOIN user_site_scope us ON us.site_id=s.id AND us.user_id=? ";
        q+=" WHERE 1=1 ";const QString status=p.value("status").toString(),severity=p.value("severity").toString();
        if(!status.isEmpty())q+=" AND i.status=? ";if(!severity.isEmpty())q+=" AND i.severity=? ";q+=" ORDER BY i.occurred_at DESC LIMIT ?";
        sqlite3_stmt* s=nullptr;if(!prepare(db_,q,&s,nullptr)){berr(e,"INTERNAL","incident list failed");return {};}
        int i=1;if(!isRoot(requester))sqlite3_bind_text(s,i++,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(!status.isEmpty())sqlite3_bind_text(s,i++,status.toUtf8().constData(),-1,SQLITE_TRANSIENT);if(!severity.isEmpty())sqlite3_bind_text(s,i++,severity.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_int(s,i,std::clamp(p.value("limit").toInt(100),1,500));QJsonArray out;
        while(sqlite3_step(s)==SQLITE_ROW)out.append(QJsonObject{{"id",text(s,0)},{"incidentNo",text(s,1)},{"title",text(s,2)},{"status",text(s,3)},{"severity",text(s,4)},{"occurredAt",text(s,5)},{"assigneeUserId",text(s,6)},{"siteId",text(s,7)},{"siteName",text(s,8)},{"channelName",text(s,9)}});sqlite3_finalize(s);
        return QJsonObject{{"incidents",out}};
    }
    if(method=="incident.detail"){if(!authorize(requester,"incident.view","",e))return {};return loadIncident(requester,p.value("incidentId").toString(),e,true);}
    if(method=="incident.assist"){
        if(!authorize(requester,"incident.view","",e))return {};
        const QString incidentId=p.value("incidentId").toString();
        if(incidentId.isEmpty()){berr(e,"BAD_REQUEST","incidentId is required");return {};}
        QJsonObject incident=loadIncident(requester,incidentId,e,true);
        if(e.isError())return {};
        const QString siteId=incident.value("siteId").toString();
        const QString channelId=incident.value("channelId").toString();
        const QString severity=incident.value("severity").toString();
        const QString status=incident.value("status").toString();
        const QJsonArray evidence=incident.value("evidence").toArray();

        QJsonObject report;
        sqlite3_stmt* rs=nullptr;
        if(agentDb_&&prepare(agentDb_,"SELECT id,summary,risk_level,generated_by,published_at,report_json FROM agent_report_v2 WHERE site_id=? ORDER BY published_at DESC LIMIT 1",&rs,nullptr)){
            sqlite3_bind_text(rs,1,siteId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            if(sqlite3_step(rs)==SQLITE_ROW){
                const QJsonObject stored=QJsonDocument::fromJson(text(rs,5).toUtf8()).object();
                report=QJsonObject{{"id",text(rs,0)},{"summary",text(rs,1)},{"riskLevel",text(rs,2)},{"generatedBy",text(rs,3)},{"publishedAt",text(rs,4)},
                                   {"findings",stored.value("findings").toArray()},{"recommendations",stored.value("recommendations").toArray()},{"citations",stored.value("citations").toArray()}};
            }
            sqlite3_finalize(rs);
        }

        QJsonArray relatedEvents;QSet<QString> relatedSeqs;
        sqlite3_stmt* es=nullptr;
        if(prepare(db_,"SELECT seq,event_type,entity_id,severity,reason,payload_json,created_at FROM situation_event WHERE site_id=? ORDER BY seq DESC LIMIT 300",&es,nullptr)){
            sqlite3_bind_text(es,1,siteId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            while(sqlite3_step(es)==SQLITE_ROW){
                const QString eventType=text(es,1),entityId=text(es,2),payload=text(es,5);
                const bool relevant=entityId==incidentId||payload.contains(incidentId);
                if(!relevant)continue;
                const qint64 seq=sqlite3_column_int64(es,0);
                relatedEvents.append(QJsonObject{{"seq",seq},{"eventType",eventType},{"entityId",entityId},{"severity",text(es,3)},{"reason",text(es,4)},{"createdAt",text(es,6)}});
                relatedSeqs.insert(QString::number(seq));
                if(relatedEvents.size()>=8)break;
            }
            sqlite3_finalize(es);
        }

        QJsonArray briefs;QJsonArray suggestionItems;QJsonArray hypotheses;QJsonArray citations;
        QSet<QString> seenSuggestions,seenHypotheses,seenCitations;
        const auto addSuggestion=[&](const QString& text,const QString& source,const QJsonArray& factIds=QJsonArray{}){
            const QString clean=text.trimmed().left(500);
            if(clean.isEmpty()||seenSuggestions.contains(clean))return;
            seenSuggestions.insert(clean);
            suggestionItems.append(QJsonObject{{"text",clean},{"source",source},{"factIds",factIds}});
        };
        const auto addHypothesis=[&](const QString& text,const QString& source){
            const QString clean=text.trimmed().left(500);
            if(clean.isEmpty()||seenHypotheses.contains(clean))return;
            seenHypotheses.insert(clean);
            hypotheses.append(QJsonObject{{"text",clean},{"source",source}});
        };
        const auto addCitation=[&](const QJsonValue& value){
            const QJsonObject c=value.toObject();
            const QString factId=c.value("factId").toString().trimmed().left(128);
            if(factId.isEmpty()||seenCitations.contains(factId))return;
            seenCitations.insert(factId);
            citations.append(QJsonObject{{"factId",factId},{"label",c.value("label").toString().left(160)}});
        };

        if(!relatedSeqs.isEmpty()){
            sqlite3_stmt* bs=nullptr;
            if(prepare(db_,"SELECT id,report_id,event_key,event_type,severity,title,summary,suggestions_json,citations_json,hypotheses_json,created_at FROM agent_event_brief WHERE site_id=? ORDER BY created_at DESC LIMIT 60",&bs,nullptr)){
                sqlite3_bind_text(bs,1,siteId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
                while(sqlite3_step(bs)==SQLITE_ROW){
                    const QString eventKey=text(bs,2);
                    if(!eventKey.startsWith("event:"))continue;
                    if(!relatedSeqs.contains(eventKey.mid(6)))continue;
                    briefs.append(QJsonObject{{"id",text(bs,0)},{"reportId",text(bs,1)},{"eventKey",eventKey},{"eventType",text(bs,3)},{"severity",text(bs,4)},{"title",text(bs,5)},{"summary",text(bs,6)},{"createdAt",text(bs,10)}});
                    for(const QJsonValue& v:QJsonDocument::fromJson(text(bs,7).toUtf8()).array())addSuggestion(v.toString(),"agent");
                    for(const QJsonValue& v:QJsonDocument::fromJson(text(bs,8).toUtf8()).array())addCitation(v);
                    for(const QJsonValue& v:QJsonDocument::fromJson(text(bs,9).toUtf8()).array())addHypothesis(v.toString(),"agent");
                }
                sqlite3_finalize(bs);
            }
        }

        for(const QJsonValue& v:report.value("recommendations").toArray()){
            const QJsonObject r=v.toObject();
            addSuggestion(r.value("text").toString(),"agent",r.value("factIds").toArray());
        }
        for(const QJsonValue& v:report.value("citations").toArray())addCitation(v);
        for(const QJsonValue& v:report.value("findings").toArray()){
            const QJsonObject f=v.toObject();
            const QString type=f.value("type").toString();
            if(type=="SENSOR_FAULT_HYPOTHESIS"||type=="RELATED_NODE_ANOMALY"||type=="CONNECTOR_UNHEALTHY"){
                addHypothesis(f.value("title").toString()+QStringLiteral("：")+f.value("detail").toString(),"agent");
            }
        }

        if(status=="OPEN"||status=="REOPENED")addSuggestion("先受理险情并明确现场负责人，确认是否需要立即到现场核查。","rules");
        else if(status=="ACKNOWLEDGED"||status=="ASSIGNED")addSuggestion("开始处置并记录现场核查结果，优先核对报警点位与视频/遥测证据是否一致。","rules");
        else if(status=="PROCESSING")addSuggestion("汇总现场核查与处置结果，判断是真实险情还是误报后提交处置结果。","rules");
        else if(status=="RESOLVED")addSuggestion("复核证据片段、处置记录与关联传感器数据后关闭险情。","rules");
        else if(status=="CLOSED")addSuggestion("如再次出现同类触发，复核规则阈值、测点校准与关联节点状态。","rules");
        if(severity=="critical"||severity=="high")addSuggestion("按高危/紧急等级启动现场确认，保持视频与传感器交叉验证，避免仅凭单点数据定性。","rules");
        else addSuggestion("持续关注关联测点趋势，确认是否存在传感器漂移或通信链路异常。","rules");
        bool evidenceReady=false;
        for(const QJsonValue& v:evidence){if(v.toObject().value("status").toString()=="READY"){evidenceReady=true;break;}}
        if(!evidenceReady)addSuggestion("证据片段尚未就绪时，可先通过实时预览与遥测数据核实，不要仅凭单点数据定性。","rules");

        QJsonArray relatedNodes;QJsonArray relatedScenarios;QSet<QString> scenarioSeen;
        QString deviceId;sqlite3_stmt* ds=nullptr;
        if(prepare(db_,"SELECT device_id FROM channel WHERE id=?",&ds,nullptr)){
            sqlite3_bind_text(ds,1,channelId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            if(sqlite3_step(ds)==SQLITE_ROW)deviceId=text(ds,0);
            sqlite3_finalize(ds);
        }
        if(!deviceId.isEmpty()){
            QString nodeId;sqlite3_stmt* ns=nullptr;
            if(prepare(db_,"SELECT id FROM topology_node WHERE ref_type='DEVICE' AND ref_id=?",&ns,nullptr)){
                sqlite3_bind_text(ns,1,deviceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
                if(sqlite3_step(ns)==SQLITE_ROW)nodeId=text(ns,0);
                sqlite3_finalize(ns);
            }
            if(!nodeId.isEmpty()){
                const auto addNode=[&](const QString& id,const QString& relation){
                    sqlite3_stmt* n2=nullptr;
                    if(prepare(db_,"SELECT id,display_name,node_kind,status FROM topology_node WHERE id=?",&n2,nullptr)){
                        sqlite3_bind_text(n2,1,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);
                        if(sqlite3_step(n2)==SQLITE_ROW)relatedNodes.append(QJsonObject{{"id",text(n2,0)},{"displayName",text(n2,1)},{"nodeKind",text(n2,2)},{"status",text(n2,3)},{"relation",relation}});
                        sqlite3_finalize(n2);
                    }
                };
                addNode(nodeId,"SELF");
                sqlite3_stmt* ed=nullptr;
                if(prepare(db_,"SELECT CASE WHEN source_node_id=? THEN target_node_id ELSE source_node_id END,relation_type FROM topology_edge WHERE source_node_id=? OR target_node_id=? ORDER BY id LIMIT 12",&ed,nullptr)){
                    sqlite3_bind_text(ed,1,nodeId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
                    sqlite3_bind_text(ed,2,nodeId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
                    sqlite3_bind_text(ed,3,nodeId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
                    while(sqlite3_step(ed)==SQLITE_ROW)addNode(text(ed,0),text(ed,1));
                    sqlite3_finalize(ed);
                }
                sqlite3_stmt* sc=nullptr;
                if(prepare(db_,"SELECT s.id,s.name,s.remark,s.color FROM scenario_node sn JOIN scenario s ON s.id=sn.scenario_id WHERE sn.node_id=? AND s.status='ACTIVE' ORDER BY s.name LIMIT 8",&sc,nullptr)){
                    sqlite3_bind_text(sc,1,nodeId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
                    while(sqlite3_step(sc)==SQLITE_ROW){
                        const QString sid=text(sc,0);
                        if(scenarioSeen.contains(sid))continue;
                        scenarioSeen.insert(sid);
                        relatedScenarios.append(QJsonObject{{"id",sid},{"name",text(sc,1)},{"remark",text(sc,2)},{"color",text(sc,3)}});
                    }
                    sqlite3_finalize(sc);
                }
            }
        }
        if(!relatedNodes.isEmpty())addSuggestion("结合设备网络中的关联节点与场景闭包交叉核对，排除传感器或通信链路故障。","rules");

        QString summaryText;QString summarySource;QString summaryGeneratedBy="rules";QString summaryReportId;QString summaryPublishedAt;
        if(!briefs.isEmpty()){
            const QJsonObject first=briefs.first().toObject();
            summaryText=first.value("summary").toString().left(1000);
            summarySource="agent_event_brief";
            summaryReportId=first.value("reportId").toString();
            summaryPublishedAt=first.value("createdAt").toString();
            sqlite3_stmt* gs=nullptr;
            if(agentDb_&&prepare(agentDb_,"SELECT generated_by FROM agent_report_v2 WHERE id=?",&gs,nullptr)){
                sqlite3_bind_text(gs,1,summaryReportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
                if(sqlite3_step(gs)==SQLITE_ROW)summaryGeneratedBy=text(gs,0);
                sqlite3_finalize(gs);
            }
        } else if(!report.isEmpty()){
            summaryText=report.value("summary").toString().left(1000);
            summarySource="agent_report";
            summaryGeneratedBy=report.value("generatedBy").toString("rules");
            summaryReportId=report.value("id").toString();
            summaryPublishedAt=report.value("publishedAt").toString();
        }
        if(summaryText.trimmed().isEmpty()){
            summarySource="rules";summaryGeneratedBy="rules";
            summaryText=QStringLiteral("险情“%1”（%2）当前状态为 %3，等级为 %4，发生于 %5 · %6。")
                .arg(incident.value("title").toString(),incident.value("incidentNo").toString(),status,severity,
                     incident.value("siteName").toString(),incident.value("channelName").toString());
            if(!incident.value("description").toString().trimmed().isEmpty())summaryText+=QStringLiteral(" 描述：")+incident.value("description").toString().left(400);
            if(!evidence.isEmpty())summaryText+=QStringLiteral(" 证据状态：%1。").arg(evidence.first().toObject().value("status").toString("UNKNOWN"));
            if(!relatedNodes.isEmpty())summaryText+=QStringLiteral(" 关联拓扑节点 %1 个、场景闭包 %2 个。").arg(relatedNodes.size()).arg(relatedScenarios.size());
        }

        // Deterministic fallback advice is deliberately one coherent paragraph:
        // AI guidance (when available) replaces it as a single reasoned text.
        const QString incidentTitle=incident.value("title").toString().trimmed();
        const QString severityText=severity==QStringLiteral("critical")?QStringLiteral("紧急")
            :severity==QStringLiteral("high")?QStringLiteral("高危")
            :severity==QStringLiteral("medium")?QStringLiteral("关注"):QStringLiteral("提示");
        const QString statusText=status==QStringLiteral("OPEN")?QStringLiteral("待受理")
            :status==QStringLiteral("ACKNOWLEDGED")?QStringLiteral("已受理")
            :status==QStringLiteral("ASSIGNED")?QStringLiteral("已指派")
            :status==QStringLiteral("PROCESSING")?QStringLiteral("处置中")
            :status==QStringLiteral("RESOLVED")?QStringLiteral("待复核")
            :status==QStringLiteral("CLOSED")?QStringLiteral("已关闭")
            :status==QStringLiteral("FALSE_POSITIVE")?QStringLiteral("误报") :status;
        QString fallbackAdvice=QStringLiteral("险情“%1”当前为%2等级、%3状态。")
            .arg(incidentTitle.left(80),severityText,statusText);
        if(severity==QStringLiteral("critical")||severity==QStringLiteral("high")){
            fallbackAdvice+=QStringLiteral("建议立即组织现场复核，优先保持视频与传感器数据交叉验证，避免仅凭单点报警直接定性。");
        }else{
            fallbackAdvice+=QStringLiteral("建议先核对报警点位、实时视频与遥测趋势，再决定现场核查顺序。");
        }
        if(!relatedNodes.isEmpty()){
            fallbackAdvice+=QStringLiteral("同时应沿设备网络核查 %1 个关联节点及所在场景闭包，判断异常是否可能来自传感器漂移、采样链路或上下游工艺波动。")
                .arg(relatedNodes.size());
        }else if(!report.isEmpty()){
            fallbackAdvice+=QStringLiteral("可结合最近一次态势报告与证据片段交叉判断真实险情或误报。");
        }
        if(status==QStringLiteral("OPEN")||status==QStringLiteral("REOPENED")){
            fallbackAdvice+=QStringLiteral("当前险情尚未受理，请先明确负责人并记录首轮核查结论。");
        }else if(status==QStringLiteral("ACKNOWLEDGED")||status==QStringLiteral("ASSIGNED")){
            fallbackAdvice+=QStringLiteral("请在处置记录中写清现场核查结果与证据一致性判断。");
        }else if(status==QStringLiteral("PROCESSING")){
            fallbackAdvice+=QStringLiteral("完成核查后提交处置结果并保留可审计依据。");
        }
        const QJsonObject summary{{"text",summaryText},{"source",summarySource},{"generatedBy",summaryGeneratedBy},
                                  {"reportId",summaryReportId},{"publishedAt",summaryPublishedAt},
                                  {"riskLevel",report.value("riskLevel").toString(severity)}};
        const QJsonObject advice{{"text",fallbackAdvice},{"source","rules"},{"generatedBy","rules"}};
        return QJsonObject{{"incidentId",incidentId},{"siteId",siteId},{"generatedAt",now()},
                           {"summary",summary},{"advice",advice},
                           {"suggestions",suggestionItems},{"hypotheses",hypotheses},
                           {"citations",citations},{"relatedEvents",relatedEvents},
                           {"relatedNodes",relatedNodes},{"relatedScenarios",relatedScenarios},
                           {"disclosure",QStringLiteral("事件摘要与处置意见基于固定快照、业务事件摘要、设备网络和规则事实生成；AI 仅提供只读参考，不会自动改变险情状态、通知或控制设备。")}};
    }
    if(method=="incident.transition"){
        const QString incidentId=p.value("incidentId").toString(),action=p.value("action").toString();
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT i.status,i.version,i.site_id,i.description FROM incident i WHERE i.id=?",&s,nullptr)){berr(e,"INTERNAL","incident query failed");return {};}
        sqlite3_bind_text(s,1,incidentId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);berr(e,"NOT_FOUND","incident not found");return {};}
        const QString from=text(s,0);const int version=sqlite3_column_int(s,1);const QString site=text(s,2);sqlite3_finalize(s);
        const QSet<QString> allowed={ "OPEN","ACKNOWLEDGED","ASSIGNED","PROCESSING","RESOLVED","FALSE_POSITIVE","CLOSED","REOPENED" };
        if(!allowed.contains(from)){berr(e,"CONFLICT","invalid current state");return {};}
        QString perm,to;if(action=="acknowledge"){perm="incident.handle";to="ACKNOWLEDGED";if(from!="OPEN"&&from!="REOPENED"){berr(e,"CONFLICT","invalid transition");return {};}}
        else if(action=="assign"){perm="incident.assign";to="ASSIGNED";if(from=="CLOSED"||from=="RESOLVED"||from=="PROCESSING"){berr(e,"CONFLICT","invalid transition");return {};}}
        else if(action=="start"){perm="incident.handle";to="PROCESSING";if(from!="ACKNOWLEDGED"&&from!="ASSIGNED"&&from!="REOPENED"&&from!="RESOLVED"){berr(e,"CONFLICT","invalid transition");return {};}}
        else if(action=="resolve"){perm="incident.handle";to="RESOLVED";if(from!="PROCESSING"){berr(e,"CONFLICT","invalid transition");return {};}}
        else if(action=="close"){perm="incident.close";to="CLOSED";if(from!="RESOLVED"&&from!="FALSE_POSITIVE"){berr(e,"CONFLICT","invalid transition");return {};}}
        else if(action=="false_positive"){perm="incident.false_positive";to="FALSE_POSITIVE";if(from=="CLOSED"||from=="RESOLVED"){berr(e,"CONFLICT","invalid transition");return {};}}
        else if(action=="reopen"){perm="incident.reopen";to="REOPENED";if(from!="CLOSED"&&from!="FALSE_POSITIVE"){berr(e,"CONFLICT","invalid transition");return {};}}
        else {berr(e,"BAD_REQUEST","unknown incident action");return {};}
        if(!authorize(requester,perm,site,e))return {};
        if(p.contains("expectedVersion")&&p.value("expectedVersion").toInt()!=version){berr(e,"CONFLICT","incident version changed");return {};}
        if(action=="resolve"&&p.value("result").toString().trimmed().isEmpty()){berr(e,"BAD_REQUEST","resolution result is required");return {};}
        if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){berr(e,"INTERNAL","transition failed");return {};}
        QString q="UPDATE incident SET status=?,assignee_user_id=CASE WHEN ?<>'' THEN ? ELSE assignee_user_id END,version=version+1,updated_at=? WHERE id=? AND version=?";
        if(!prepare(db_,q,&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);berr(e,"INTERNAL","transition update failed");return {};}
        const QString assignee=p.value("assigneeUserId").toString();sqlite3_bind_text(s,1,to.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,assignee.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,assignee.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,incidentId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int(s,6,version);
        if(sqlite3_step(s)!=SQLITE_DONE||sqlite3_changes(db_)!=1){sqlite3_finalize(s);exec(db_,"ROLLBACK;",nullptr);berr(e,"CONFLICT","incident changed concurrently");return {};}sqlite3_finalize(s);
        q="INSERT INTO incident_action(id,incident_id,actor_user_id,action_type,from_status,to_status,note,result,created_at) VALUES(?,?,?,?,?,?,?,?,?)";
        if(!prepare(db_,q,&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);berr(e,"INTERNAL","transition action failed");return {};}
        sqlite3_bind_text(s,1,newId().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,incidentId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,4,action.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,from.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,to.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,7,p.value("note").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,8,p.value("result").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,9,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
        audit(requester,"INCIDENT_"+action.toUpper(),"INCIDENT",incidentId,"SUCCESS",from+"->"+to);
        if(!exec(db_,"COMMIT;",nullptr)){berr(e,"INTERNAL","transition commit failed");return {};}
        emitSituationEvent(site,to=="CLOSED"?"INCIDENT_CLOSED":"INCIDENT_UPDATED",incidentId,
                           to=="CLOSED"?"low":"medium","incident-"+action,
                           QJsonObject{{"fromStatus",from},{"toStatus",to},{"version",version+1}});
        return QJsonObject{{"id",incidentId},{"status",to},{"siteId",site},{"version",version+1}};
    }
    berr(e,"BAD_REQUEST","unknown incident method");return {};
}

QJsonObject DataStore::methodEvidence(const QString& method,const QJsonObject& p,ProjectError& e){
    const QString requester=p.value("requesterUserId").toString();
    if(method=="evidence.status"){
        if(requester.isEmpty()||!authorize(requester,"evidence.view","",e))return {};
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT e.id,e.incident_id,e.channel_id,e.status,e.sha256,e.file_size,e.duration_ms,e.coverage_ratio,e.created_at,e.updated_at,i.site_id FROM evidence_clip e JOIN incident i ON i.id=e.incident_id WHERE e.incident_id=? ORDER BY e.created_at DESC",&s,nullptr)){berr(e,"INTERNAL","evidence query failed");return {};}
        sqlite3_bind_text(s,1,p.value("incidentId").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);QJsonArray out;
        while(sqlite3_step(s)==SQLITE_ROW){if(!userInSite(requester,text(s,10)))continue;out.append(QJsonObject{{"id",text(s,0)},{"incidentId",text(s,1)},{"channelId",text(s,2)},{"status",text(s,3)},{"sha256",text(s,4)},{"fileSize",integer(s,5)},{"durationMs",integer(s,6)},{"coverageRatio",sqlite3_column_double(s,7)},{"createdAt",text(s,8)},{"updatedAt",text(s,9)}});}sqlite3_finalize(s);return QJsonObject{{"evidence",out}};
    }
    if(method=="evidence.update"){
        if(requester.isEmpty()||!authorize(requester,"evidence.view","",e))return {};
        const QString id=p.value("evidenceId").toString();if(id.isEmpty()){berr(e,"BAD_REQUEST","evidenceId is required");return {};}
        sqlite3_stmt* s=nullptr;QString q="UPDATE evidence_clip SET status=?,object_key=?,sha256=?,file_size=?,duration_ms=?,coverage_ratio=?,actual_started_at=?,actual_ended_at=?,failure_code=?,failure_detail=?,updated_at=? WHERE id=?";
        if(!prepare(db_,q,&s,nullptr)){berr(e,"INTERNAL","evidence update failed");return {};}
        sqlite3_bind_text(s,1,p.value("status").toString("READY").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,p.value("objectKey").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,3,p.value("sha256").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int64(s,4,p.value("fileSize").toInteger());sqlite3_bind_int64(s,5,p.value("durationMs").toInteger());sqlite3_bind_double(s,6,p.value("coverageRatio").toDouble());
        sqlite3_bind_text(s,7,p.value("actualStartedAt").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,8,p.value("actualEndedAt").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,9,p.value("failureCode").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,10,p.value("failureDetail").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,11,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,12,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_step(s);sqlite3_finalize(s);audit(requester,"EVIDENCE_UPDATE","EVIDENCE",id,"SUCCESS",p.value("status").toString());return QJsonObject{{"updated",true}};
    }
    if(method=="evidence.lookup"){
        if(requester.isEmpty()||!authorize(requester,"evidence.view","",e))return {};
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT e.id,e.incident_id,e.channel_id,e.status,e.object_key,e.sha256,e.file_size,e.duration_ms,e.coverage_ratio,i.site_id FROM evidence_clip e JOIN incident i ON i.id=e.incident_id WHERE e.id=?",&s,nullptr)){berr(e,"INTERNAL","evidence lookup failed");return {};}
        sqlite3_bind_text(s,1,p.value("evidenceId").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);berr(e,"NOT_FOUND","evidence not found");return {};}
        const QString site=text(s,9);if(!userInSite(requester,site)){sqlite3_finalize(s);berr(e,"NOT_FOUND","evidence not found");return {};}
        if(text(s,3)!="READY"||text(s,4).isEmpty()){sqlite3_finalize(s);berr(e,"CONFLICT","evidence is not ready");return {};}
        QByteArray nonce;fgRandomBytes(nonce,16);
        QJsonObject claim{{"module","fg-media"},{"evidenceId",text(s,0)},{"objectKey",text(s,4)},{"action","read"},{"expiresAt",QDateTime::currentDateTimeUtc().addSecs(300).toSecsSinceEpoch()},{"nonce",QString::fromLatin1(nonce.toBase64())}};
        QString derr;const QByteArray cipher=fgTicketProtect(QJsonDocument(claim).toJson(QJsonDocument::Compact),&derr);
        if(cipher.isEmpty()){sqlite3_finalize(s);berr(e,"INTERNAL","ticket generation failed");return {};}
        QJsonObject out{{"id",text(s,0)},{"incidentId",text(s,1)},{"channelId",text(s,2)},{"status",text(s,3)},{"sha256",text(s,5)},{"fileSize",integer(s,6)},{"durationMs",integer(s,7)},{"coverageRatio",sqlite3_column_double(s,8)},{"evidenceTicket",QString::fromLatin1(cipher.toBase64())}};
        sqlite3_finalize(s);audit(requester,"EVIDENCE_LOOKUP","EVIDENCE",out.value("id").toString(),"SUCCESS");return out;
    }
    if(method=="recording.segment.complete"){
        if(requester.isEmpty()||!authorize(requester,"media.playback.view","",e))return {};
        sqlite3_stmt* s=nullptr;QString q="INSERT OR REPLACE INTO recording_segment(id,channel_id,started_at,ended_at,duration_ms,object_key,status,codec,file_size,sha256,created_at) VALUES(?,?,?,?,?,?,?,?,?,?,?)";
        if(!prepare(db_,q,&s,nullptr)){berr(e,"INTERNAL","segment insert failed");return {};}
        sqlite3_bind_text(s,1,p.value("id").toString(newId()).toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,p.value("channelId").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,3,p.value("startedAt").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,p.value("endedAt").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int64(s,5,p.value("durationMs").toInteger());
        sqlite3_bind_text(s,6,p.value("objectKey").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,7,"INDEXED",-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,8,p.value("codec").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int64(s,9,p.value("fileSize").toInteger());sqlite3_bind_text(s,10,p.value("sha256").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,11,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);return QJsonObject{{"indexed",true}};
    }
    if(method=="media.timeline"){if(requester.isEmpty()||!authorize(requester,"media.playback.view","",e))return {};sqlite3_stmt* s=nullptr;QString q="SELECT id,channel_id,started_at,ended_at,duration_ms,status,codec,file_size FROM recording_segment WHERE channel_id=? AND ended_at>=? ORDER BY started_at LIMIT 500";if(!prepare(db_,q,&s,nullptr)){berr(e,"INTERNAL","timeline query failed");return {};}sqlite3_bind_text(s,1,p.value("channelId").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,p.value("from").toString("1970-01-01T00:00:00Z").toUtf8().constData(),-1,SQLITE_TRANSIENT);QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW)out.append(QJsonObject{{"id",text(s,0)},{"channelId",text(s,1)},{"startedAt",text(s,2)},{"endedAt",text(s,3)},{"durationMs",integer(s,4)},{"status",text(s,5)},{"codec",text(s,6)},{"fileSize",integer(s,7)}});sqlite3_finalize(s);return QJsonObject{{"segments",out}};}
    berr(e,"BAD_REQUEST","unknown evidence method");return {};
}


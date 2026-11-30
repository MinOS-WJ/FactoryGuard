#include "data_store.h"
#include "crypto.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QMap>
#include <QMutex>
#include <QUuid>
#include <algorithm>

static void oerr(ProjectError& e,const QString& c,const QString& m,bool r=false){e.code=c;e.message=m;e.retryable=r;}
struct DataAgentContext { QString siteId; QString serviceId; QSet<QString> tools; qint64 expiresAt=0; };
static QMutex g_agentContextMutex;
static QMap<QString,DataAgentContext> g_agentContexts;
static QString installDataAgentContext(const QJsonObject& p){
    DataAgentContext c;c.siteId=p.value("siteId").toString();c.serviceId=p.value("serviceId").toString("factoryguard-agent");c.expiresAt=QDateTime::currentSecsSinceEpoch()+300;
    for(const auto& v:p.value("tools").toArray())c.tools.insert(v.toString());
    const QString token=QUuid::createUuid().toString(QUuid::WithoutBraces);QMutexLocker lock(&g_agentContextMutex);g_agentContexts[token]=c;return token;
}
static bool validDataAgentContext(const QJsonObject& p,const QString& tool,QString* site){
    const QString token=p.value("contextToken").toString();QMutexLocker lock(&g_agentContextMutex);auto it=g_agentContexts.find(token);
    if(it==g_agentContexts.end()||it->expiresAt<QDateTime::currentSecsSinceEpoch()||!it->tools.contains(tool))return false;if(site)*site=it->siteId;return true;
}
static bool queryRow(sqlite3* db,const QString& sql,const QString& a,QString& out){sqlite3_stmt* s=nullptr;if(sqlite3_prepare_v2(db,sql.toUtf8().constData(),-1,&s,nullptr)!=SQLITE_OK)return false;sqlite3_bind_text(s,1,a.toUtf8().constData(),-1,SQLITE_TRANSIENT);if(sqlite3_step(s)==SQLITE_ROW){const auto* v=sqlite3_column_text(s,0);out=v?QString::fromUtf8(reinterpret_cast<const char*>(v)):QString();sqlite3_finalize(s);return true;}sqlite3_finalize(s);return false;}

QJsonObject DataStore::loadReport(const QString& reportId,ProjectError& e){
    sqlite3_stmt* s=nullptr;if(!prepare(agentDb_,"SELECT id,agent_run_id,site_id,report_type,risk_level,summary,status,visibility_scope,data_started_at,data_ended_at,published_at FROM agent_report WHERE id=?",&s,nullptr)){oerr(e,"INTERNAL","report query failed");return {};}
    sqlite3_bind_text(s,1,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);oerr(e,"NOT_FOUND","report not found");return {};}
    QJsonObject out{{"id",text(s,0)},{"runId",text(s,1)},{"siteId",text(s,2)},{"reportType",text(s,3)},{"riskLevel",text(s,4)},{"summary",text(s,5)},{"status",text(s,6)},{"visibilityScope",text(s,7)},{"dataStartedAt",text(s,8)},{"dataEndedAt",text(s,9)},{"publishedAt",text(s,10)}};sqlite3_finalize(s);
    QJsonArray citations;if(prepare(agentDb_,"SELECT citation_type,target_id,label FROM agent_report_citation WHERE report_id=?",&s,nullptr)){sqlite3_bind_text(s,1,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);while(sqlite3_step(s)==SQLITE_ROW)citations.append(QJsonObject{{"type",text(s,0)},{"targetId",text(s,1)},{"label",text(s,2)}});sqlite3_finalize(s);}out["citations"]=citations;return out;
}

QJsonObject DataStore::methodAgent(const QString& method,const QJsonObject& p,ProjectError& e){
    if(method=="agent.context.install"){const QString token=installDataAgentContext(p);return QJsonObject{{"token",token},{"expiresInSeconds",300}};}
    if(method=="agent.context.revoke"){QMutexLocker lock(&g_agentContextMutex);g_agentContexts.remove(p.value("token").toString());return QJsonObject{{"revoked",true}};}
    if(method=="agent.run.begin"){
        const QString id=newId(),ts=now(),site=p.value("siteId").toString("site-demo");
        sqlite3_stmt* s=nullptr;if(!prepare(agentDb_,"INSERT INTO agent_run(id,schedule_id,trigger_type,status,site_id,started_at) VALUES(?,?,?,'RUNNING',?,?)",&s,nullptr)){oerr(e,"INTERNAL","agent run insert failed");return {};}
        sqlite3_bind_text(s,1,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,p.value("scheduleId").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,p.value("triggerType").toString("SCHEDULED").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);return QJsonObject{{"runId",id},{"siteId",site},{"startedAt",ts}};
    }
    if(method=="agent.run.finish"){
        sqlite3_stmt* s=nullptr;if(!prepare(agentDb_,"UPDATE agent_run SET status=?,finished_at=?,error=? WHERE id=?",&s,nullptr)){oerr(e,"INTERNAL","agent run finish failed");return {};}
        sqlite3_bind_text(s,1,p.value("status").toString("DONE").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,p.value("error").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,p.value("runId").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);return QJsonObject{{"finished",true}};
    }
    if(method=="agent.schedule_due"){
        sqlite3_stmt* s=nullptr;if(!prepare(agentDb_,"SELECT id,site_id,interval_seconds,next_run_at FROM agent_schedule WHERE enabled=1 AND (next_run_at IS NULL OR next_run_at<=?) ORDER BY next_run_at LIMIT 1",&s,nullptr)){oerr(e,"INTERNAL","schedule query failed");return {};}
        sqlite3_bind_text(s,1,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);return QJsonObject{{"due",false}};}
        const QString id=text(s,0),site=text(s,1);const int interval=sqlite3_column_int(s,2);sqlite3_finalize(s);
        const QString next=QDateTime::currentDateTimeUtc().addSecs(interval).toString(Qt::ISODateWithMs);
        if(prepare(agentDb_,"UPDATE agent_schedule SET last_run_at=?,next_run_at=? WHERE id=?",&s,nullptr)){sqlite3_bind_text(s,1,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,next.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);}
        return QJsonObject{{"due",true},{"scheduleId",id},{"siteId",site},{"triggerType","SCHEDULED"}};
    }
    if(method=="agent.tool_schema"){
        QJsonArray tools{QJsonObject{{"name","incident.list"},{"description","Read incident summaries"},{"inputSchema",QJsonObject{{"type","object"},{"properties",QJsonObject{{"siteId",QJsonObject{{"type","string"}}}}}}}}};
        tools.append(QJsonObject{{"name","incident.detail"},{"description","Read one incident"},{"inputSchema",QJsonObject{{"type","object"},{"required",QJsonArray{"incidentId"}}}}});
        tools.append(QJsonObject{{"name","evidence.status"},{"description","Read evidence status"},{"inputSchema",QJsonObject{{"type","object"},{"required",QJsonArray{"incidentId"}}}}});
        return QJsonObject{{"tools",tools}};
    }
    if(method=="agent.tool_query"){
        const QString tool=p.value("tool").toString();QString site;if(!validDataAgentContext(p,tool,&site)){oerr(e,"FORBIDDEN","agent context token invalid or tool not allowed");return {};}
        if(tool=="incident.list"){
            sqlite3_stmt* s=nullptr;QString q="SELECT id,incident_no,title,status,severity,occurred_at,channel_id FROM incident";if(!site.isEmpty())q+=" WHERE site_id=?";q+=" ORDER BY occurred_at DESC LIMIT 200";
            if(!prepare(db_,q,&s,nullptr)){oerr(e,"INTERNAL","agent incident query failed");return {};}if(!site.isEmpty())sqlite3_bind_text(s,1,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            QJsonArray items;while(sqlite3_step(s)==SQLITE_ROW)items.append(QJsonObject{{"type","incident"},{"id",text(s,0)},{"incidentNo",text(s,1)},{"title",text(s,2)},{"status",text(s,3)},{"severity",text(s,4)},{"occurredAt",text(s,5)},{"channelId",text(s,6)}});sqlite3_finalize(s);
            return QJsonObject{{"tool",tool},{"data",items},{"observedAt",now()}};
        }
        if(tool=="incident.detail"){ProjectError le;auto i=loadIncident("user-root",p.value("incidentId").toString(),le,true);if(le.isError()){e=le;return {};}return QJsonObject{{"tool",tool},{"data",i},{"observedAt",now()}};}
        if(tool=="evidence.status"){
            sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT e.id,e.incident_id,e.status,e.sha256,e.file_size,e.duration_ms,e.coverage_ratio FROM evidence_clip e JOIN incident i ON i.id=e.incident_id WHERE e.incident_id=?",&s,nullptr)){oerr(e,"INTERNAL","agent evidence query failed");return {};}
            sqlite3_bind_text(s,1,p.value("incidentId").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);QJsonArray items;while(sqlite3_step(s)==SQLITE_ROW)items.append(QJsonObject{{"type","evidence"},{"id",text(s,0)},{"incidentId",text(s,1)},{"status",text(s,2)},{"sha256",text(s,3)},{"fileSize",integer(s,4)},{"durationMs",integer(s,5)},{"coverageRatio",sqlite3_column_double(s,6)}});sqlite3_finalize(s);return QJsonObject{{"tool",tool},{"data",items},{"observedAt",now()}};
        }
        oerr(e,"FORBIDDEN","tool is not in the read-only whitelist");return {};
    }
    if(method=="agent.report_create"){
        const QString reportId=newId(),runId=p.value("runId").toString(),site=p.value("siteId").toString("site-demo"),ts=now();
        if(runId.isEmpty()||site.isEmpty()){oerr(e,"BAD_REQUEST","runId and siteId are required");return {};}sqlite3_stmt* runScope=nullptr;if(!prepare(agentDb_,"SELECT site_id FROM agent_run WHERE id=?",&runScope,nullptr)){oerr(e,"INTERNAL","agent run query failed");return {};}sqlite3_bind_text(runScope,1,runId.toUtf8().constData(),-1,SQLITE_TRANSIENT);if(sqlite3_step(runScope)!=SQLITE_ROW||text(runScope,0)!=site){sqlite3_finalize(runScope);oerr(e,"FORBIDDEN","report site does not match run scope");return {};}sqlite3_finalize(runScope);
        if(!exec(agentDb_,"BEGIN IMMEDIATE;",nullptr)){oerr(e,"INTERNAL","agent report transaction failed");return {};}
        sqlite3_stmt* s=nullptr;QString q="INSERT INTO agent_report(id,agent_run_id,site_id,report_type,risk_level,summary,status,visibility_scope,data_started_at,data_ended_at,published_at) VALUES(?,?,?,?,?,?,'PUBLISHED',?,?,?,?)";
        if(!prepare(agentDb_,q,&s,nullptr)){exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","report insert failed");return {};}
        sqlite3_bind_text(s,1,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,runId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,4,p.value("reportType").toString("LIVE_SITUATION").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,p.value("riskLevel").toString("low").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,p.value("summary").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,7,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,8,p.value("dataStartedAt").toString(ts).toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,9,p.value("dataEndedAt").toString(ts).toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,10,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
        for(const auto& v:p.value("citations").toArray()){
            const QJsonObject c=v.toObject();if(!prepare(agentDb_,"INSERT OR IGNORE INTO agent_report_citation(report_id,citation_type,target_id,label) VALUES(?,?,?,?)",&s,nullptr))continue;
            sqlite3_bind_text(s,1,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,c.value("type").toString("fact").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,c.value("targetId").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,c.value("label").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
        }
        for(const auto& v:p.value("findings").toArray()){
            const QJsonObject f=v.toObject();if(!prepare(agentDb_,"INSERT INTO agent_finding(id,agent_run_id,site_id,severity,finding_type,status,title,detail,confidence,created_at) VALUES(?,?,?,?,?,'OPEN',?,?,?,?)",&s,nullptr))continue;
            sqlite3_bind_text(s,1,newId().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,runId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,f.value("severity").toString("low").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,f.value("type").toString("OBSERVATION").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,f.value("title").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,7,f.value("detail").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_double(s,8,f.value("confidence").toDouble(0.8));sqlite3_bind_text(s,9,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
        }
        if(!exec(agentDb_,"COMMIT;",nullptr)){oerr(e,"INTERNAL","agent report commit failed");return {};}return QJsonObject{{"reportId",reportId},{"publishedAt",ts}};
    }
    if(method=="agent.reports.list"){
        sqlite3_stmt* s=nullptr;const QString site=p.value("siteId").toString();QString q="SELECT id,site_id,report_type,risk_level,summary,published_at FROM agent_report";if(!site.isEmpty())q+=" WHERE site_id=?";q+=" ORDER BY published_at DESC LIMIT 50";
        if(!prepare(agentDb_,q,&s,nullptr)){oerr(e,"INTERNAL","report list failed");return {};}if(!site.isEmpty())sqlite3_bind_text(s,1,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW)out.append(QJsonObject{{"id",text(s,0)},{"siteId",text(s,1)},{"reportType",text(s,2)},{"riskLevel",text(s,3)},{"summary",text(s,4)},{"publishedAt",text(s,5)}});sqlite3_finalize(s);return QJsonObject{{"reports",out}};
    }
    if(method=="agent.report.get")return loadReport(p.value("reportId").toString(),e);
    if(method=="agent.findings.list"){
        sqlite3_stmt* s=nullptr;const QString site=p.value("siteId").toString();QString q="SELECT id,site_id,severity,finding_type,status,title,detail,confidence,created_at FROM agent_finding";if(!site.isEmpty())q+=" WHERE site_id=?";q+=" ORDER BY created_at DESC LIMIT 100";
        if(!prepare(agentDb_,q,&s,nullptr)){oerr(e,"INTERNAL","finding list failed");return {};}if(!site.isEmpty())sqlite3_bind_text(s,1,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW)out.append(QJsonObject{{"id",text(s,0)},{"siteId",text(s,1)},{"severity",text(s,2)},{"type",text(s,3)},{"status",text(s,4)},{"title",text(s,5)},{"detail",text(s,6)},{"confidence",sqlite3_column_double(s,7)},{"createdAt",text(s,8)}});sqlite3_finalize(s);return QJsonObject{{"findings",out}};
    }
    if(method=="agent.task_upsert"){
        const QSet<QString> allowed={"taskId","runId","ownerServiceId","taskType","status","pinned","priority","idempotencyKey","siteId"};
        for(auto it=p.begin();it!=p.end();++it)if(!allowed.contains(it.key())){oerr(e,"BAD_REQUEST","unknown agent task field: "+it.key());return {};}
        const QString status=p.value("status").toString("QUEUED"),owner=p.value("ownerServiceId").toString();const int priority=p.value("priority").toInt();
        if(owner!="factoryguard-agent"){oerr(e,"FORBIDDEN","agent tasks are private to the agent service");return {};}
        const QString runCheck=p.value("runId").toString(),siteCheck=p.value("siteId").toString();if(runCheck.isEmpty()||siteCheck.isEmpty()){oerr(e,"BAD_REQUEST","runId and siteId are required");return {};}sqlite3_stmt* rs=nullptr;if(!prepare(agentDb_,"SELECT site_id FROM agent_run WHERE id=?",&rs,nullptr)){oerr(e,"INTERNAL","agent run query failed");return {};}sqlite3_bind_text(rs,1,runCheck.toUtf8().constData(),-1,SQLITE_TRANSIENT);if(sqlite3_step(rs)!=SQLITE_ROW||text(rs,0)!=siteCheck){sqlite3_finalize(rs);oerr(e,"FORBIDDEN","agent task site does not match run scope");return {};}sqlite3_finalize(rs);
        if(!QSet<QString>{"QUEUED","RUNNING","DONE","FAILED","CANCELLED"}.contains(status)||priority<0||priority>100){oerr(e,"BAD_REQUEST","invalid agent task state or priority");return {};}
        const QString id=p.value("taskId").toString(newId()),run=p.value("runId").toString(),site=p.value("siteId").toString(),ikey=p.value("idempotencyKey").toString(id);
        sqlite3_stmt* s=nullptr;if(!prepare(agentDb_,"INSERT OR REPLACE INTO agent_task(id,agent_run_id,owner_service_id,task_type,status,pinned,priority,idempotency_key,site_id,updated_at) VALUES(?,?,?,?,?,?,?,?,?,?)",&s,nullptr)){oerr(e,"INTERNAL","agent task upsert failed");return {};}
        sqlite3_bind_text(s,1,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,run.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,owner.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,p.value("taskType").toString("LIVE_SITUATION").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,status.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int(s,6,p.value("pinned").toBool()?1:0);sqlite3_bind_int(s,7,priority);sqlite3_bind_text(s,8,ikey.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,9,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,10,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);return QJsonObject{{"taskId",id},{"status",status}};
    }
    oerr(e,"BAD_REQUEST","unknown agent method");return {};
}

QJsonObject DataStore::methodOps(const QString& method,const QJsonObject& p,ProjectError& e){
    if(method=="ops.ingest_batch"){
        const QString id=newId(),ts=p.value("sampledAt").toString(now());const QByteArray payload=QJsonDocument(p.value("payload").toObject()).toJson(QJsonDocument::Compact);
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"INSERT INTO ops_metric_sample(id,sampled_at,metric_group,payload) VALUES(?,?,?,?)",&s,nullptr)){oerr(e,"INTERNAL","ops sample insert failed");return {};}
        sqlite3_bind_text(s,1,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,p.value("metricGroup").toString("host").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,payload.constData(),payload.size(),SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);return QJsonObject{{"recorded",true}};
    }
    if(method=="ops.metrics.query"){
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT sampled_at,metric_group,payload FROM ops_metric_sample ORDER BY sampled_at DESC LIMIT ?",&s,nullptr)){oerr(e,"INTERNAL","ops metrics query failed");return {};}sqlite3_bind_int(s,1,std::clamp(p.value("limit").toInt(300),1,1000));QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW){QJsonObject item=QJsonDocument::fromJson(text(s,2).toUtf8()).object();item["sampledAt"]=text(s,0);item["metricGroup"]=text(s,1);out.append(item);}sqlite3_finalize(s);return QJsonObject{{"samples",out}};
    }
    if(method=="ops.alert.ack"){const QString id=p.value("alertId").toString(),uid=p.value("requesterUserId").toString();if(!authorize(uid,"ops.alert.ack","",e))return {};sqlite3_stmt* s=nullptr;if(!prepare(db_,"UPDATE ops_alert SET status='ACKNOWLEDGED',acknowledged_at=?,acknowledged_by=? WHERE id=?",&s,nullptr)){oerr(e,"INTERNAL","alert update failed");return {};}sqlite3_bind_text(s,1,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,uid.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);audit(uid,"OPS_ALERT_ACK","OPS_ALERT",id,"SUCCESS");return QJsonObject{{"acknowledged",true}};}
    if(method=="ops.alert_rule.command"){
        const QString uid=p.value("requesterUserId").toString();if(!authorize(uid,"ops.alert.manage","",e))return {};
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"INSERT OR REPLACE INTO ops_alert_rule(id,metric_key,comparator,threshold,duration_seconds,severity,enabled) VALUES(?,?,?,?,?,?,?)",&s,nullptr)){oerr(e,"INTERNAL","alert rule update failed");return {};}sqlite3_bind_text(s,1,p.value("id").toString(newId()).toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,p.value("metricKey").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,p.value("comparator").toString(">=").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_double(s,4,p.value("threshold").toDouble());sqlite3_bind_int(s,5,p.value("durationSeconds").toInt(30));sqlite3_bind_text(s,6,p.value("severity").toString("warning").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int(s,7,p.value("enabled").toBool(true)?1:0);sqlite3_step(s);sqlite3_finalize(s);return QJsonObject{{"saved",true}};
    }
    oerr(e,"BAD_REQUEST","unknown ops method");return {};
}

QJsonObject DataStore::methodProvider(const QString& method,const QJsonObject& p,ProjectError& e){
    if(method=="provider.config.get"){
        const QString uid=p.value("requesterUserId").toString();if(!authorize(uid,"agent.provider.manage","",e))return {};
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT provider_mode,base_url,model,timeout_seconds,max_output_tokens,enabled,secret_cipher IS NOT NULL FROM provider_config LIMIT 1",&s,nullptr)){oerr(e,"INTERNAL","provider config query failed");return {};}if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);return QJsonObject{{"configured",false}};}QJsonObject out{{"configured",true},{"providerMode",text(s,0)},{"baseUrl",text(s,1)},{"model",text(s,2)},{"timeoutSeconds",integer(s,3)},{"maxOutputTokens",integer(s,4)},{"enabled",integer(s,5)==1},{"hasApiKey",integer(s,6)==1}};sqlite3_finalize(s);return out;
    }
    if(method=="provider.config.set"){
        const QString uid=p.value("requesterUserId").toString();if(!authorize(uid,"agent.provider.manage","",e))return {};
        QString derr;QByteArray cipher;if(p.contains("apiKey")&&!p.value("apiKey").toString().isEmpty())cipher=fgSecretProtect(p.value("apiKey").toString().toUtf8(),&derr);
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"INSERT INTO provider_config(id,provider_mode,base_url,model,secret_cipher,timeout_seconds,max_output_tokens,enabled,updated_at) VALUES('provider-default',?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET provider_mode=excluded.provider_mode,base_url=excluded.base_url,model=excluded.model,secret_cipher=CASE WHEN length(excluded.secret_cipher)>0 THEN excluded.secret_cipher ELSE provider_config.secret_cipher END,timeout_seconds=excluded.timeout_seconds,max_output_tokens=excluded.max_output_tokens,enabled=excluded.enabled,updated_at=excluded.updated_at",&s,nullptr)){oerr(e,"INTERNAL","provider config save failed");return {};}
        sqlite3_bind_text(s,1,p.value("providerMode").toString("responses").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,p.value("baseUrl").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,p.value("model").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(cipher.isEmpty())sqlite3_bind_null(s,4);else sqlite3_bind_blob(s,4,cipher.constData(),cipher.size(),SQLITE_TRANSIENT);sqlite3_bind_int(s,5,p.value("timeoutSeconds").toInt(45));sqlite3_bind_int(s,6,p.value("maxOutputTokens").toInt(1200));sqlite3_bind_int(s,7,p.value("enabled").toBool(false)?1:0);sqlite3_bind_text(s,8,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);audit(uid,"PROVIDER_CONFIG_SET","PROVIDER","provider-default","SUCCESS");return QJsonObject{{"saved",true},{"hasApiKey",!cipher.isEmpty()}};
    }
    if(method=="provider.secret.get"){
        const QString uid=p.value("requesterUserId").toString();if(!authorize(uid,"agent.provider.manage","",e))return {};
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT secret_cipher FROM provider_config WHERE id='provider-default' AND enabled=1",&s,nullptr)){oerr(e,"INTERNAL","provider secret query failed");return {};}if(sqlite3_step(s)!=SQLITE_ROW||sqlite3_column_type(s,0)==SQLITE_NULL){sqlite3_finalize(s);oerr(e,"NOT_FOUND","provider key not configured");return {};}const QByteArray cipher(reinterpret_cast<const char*>(sqlite3_column_blob(s,0)),sqlite3_column_bytes(s,0));sqlite3_finalize(s);QString derr;const QByteArray plain=fgSecretUnprotect(cipher,&derr);if(plain.isEmpty()){oerr(e,"INTERNAL","provider key decrypt failed");return {};}audit(uid,"PROVIDER_SECRET_USE","PROVIDER","provider-default","SUCCESS");return QJsonObject{{"apiKey",QString::fromUtf8(plain)}};
    }
    if(method=="integration.secret.set"){
        const QString uid=p.value("requesterUserId").toString();if(!isRoot(uid)){oerr(e,"FORBIDDEN","root only");return {};}
        const QString type=p.value("secretType").toString(),secret=p.value("secret").toString();if(type.isEmpty()||secret.isEmpty()){oerr(e,"BAD_REQUEST","secretType and secret are required");return {};}
        QString derr;const QByteArray cipher=fgSecretProtect(secret.toUtf8(),&derr);if(cipher.isEmpty()){oerr(e,"INTERNAL","secret encryption failed");return {};}
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"INSERT INTO integration_secret(id,secret_type,secret_cipher,status,updated_at) VALUES(?,?,?,'ACTIVE',?) ON CONFLICT(secret_type) DO UPDATE SET secret_cipher=excluded.secret_cipher,status='ACTIVE',updated_at=excluded.updated_at",&s,nullptr)){oerr(e,"INTERNAL","secret save failed");return {};}
        sqlite3_bind_text(s,1,newId().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,type.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_blob(s,3,cipher.constData(),cipher.size(),SQLITE_TRANSIENT);sqlite3_bind_text(s,4,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);audit(uid,"INTEGRATION_SECRET_SET","SECRET",type,"SUCCESS");return QJsonObject{{"saved",true},{"masked","********"}};
    }    if(method=="integration.secret.get"){
        const QString uid=p.value("requesterUserId").toString();if(!isRoot(uid)){oerr(e,"FORBIDDEN","root only");return {};}const QString type=p.value("secretType").toString();sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT secret_cipher FROM integration_secret WHERE secret_type=? AND status='ACTIVE'",&s,nullptr)){oerr(e,"INTERNAL","secret query failed");return {};}sqlite3_bind_text(s,1,type.toUtf8().constData(),-1,SQLITE_TRANSIENT);if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);oerr(e,"NOT_FOUND","secret not configured");return {};}const QByteArray cipher(reinterpret_cast<const char*>(sqlite3_column_blob(s,0)),sqlite3_column_bytes(s,0));sqlite3_finalize(s);QString derr;const QByteArray plain=fgSecretUnprotect(cipher,&derr);if(plain.isEmpty()){oerr(e,"INTERNAL","secret decrypt failed");return {};}audit(uid,"INTEGRATION_SECRET_USE","SECRET",type,"SUCCESS");return QJsonObject{{"secret",QString::fromUtf8(plain)}};
    }
    oerr(e,"BAD_REQUEST","unknown provider method");return {};
}

QJsonObject DataStore::methodOutbox(const QString& method,const QJsonObject& p,ProjectError& e){
    if(method=="outbox.claim"){
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT id,topic,aggregate_type,aggregate_id,payload,idempotency_key,attempts FROM outbox_message WHERE status IN ('PENDING','FAILED') AND next_retry_at<=? ORDER BY next_retry_at LIMIT 1",&s,nullptr)){oerr(e,"INTERNAL","outbox query failed");return {};}sqlite3_bind_text(s,1,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);return QJsonObject{{"claimed",false}};}QJsonObject out{{"claimed",true},{"id",text(s,0)},{"topic",text(s,1)},{"aggregateType",text(s,2)},{"aggregateId",text(s,3)},{"payload",QJsonDocument::fromJson(text(s,4).toUtf8()).object()},{"idempotencyKey",text(s,5)},{"attempts",integer(s,6)}};sqlite3_finalize(s);const QString lease=QDateTime::currentDateTimeUtc().addSecs(60).toString(Qt::ISODateWithMs);if(prepare(db_,"UPDATE outbox_message SET status='CLAIMED',attempts=attempts+1,lease_until=? WHERE id=?",&s,nullptr)){sqlite3_bind_text(s,1,lease.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,out.value("id").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);}return out;
    }
    if(method=="notification.enqueue"){
        const QString id=newId(),key=p.value("idempotencyKey").toString(),ts=now();if(key.isEmpty()){oerr(e,"BAD_REQUEST","idempotencyKey is required");return {};}
        const QByteArray payload=QJsonDocument(p.value("payload").toObject()).toJson(QJsonDocument::Compact);
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"INSERT OR IGNORE INTO outbox_message(id,topic,aggregate_type,aggregate_id,payload,idempotency_key,status,attempts,next_retry_at,created_at) VALUES(?,'notification.send',?,?,?,?,'PENDING',0,?,?)",&s,nullptr)){oerr(e,"INTERNAL","notification enqueue failed");return {};}
        sqlite3_bind_text(s,1,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,p.value("aggregateType").toString("INCIDENT").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,p.value("aggregateId").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,payload.constData(),payload.size(),SQLITE_TRANSIENT);sqlite3_bind_text(s,5,key.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,7,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);return QJsonObject{{"enqueued",true},{"idempotencyKey",key}};
    }    if(method=="outbox.complete"){
        const QString id=p.value("id").toString(),status=p.value("status").toString("SENT");sqlite3_stmt* s=nullptr;if(!prepare(db_,"UPDATE outbox_message SET status=?,last_error=?,sent_at=CASE WHEN ?='SENT' THEN ? ELSE sent_at END,next_retry_at=? WHERE id=?",&s,nullptr)){oerr(e,"INTERNAL","outbox complete failed");return {};}sqlite3_bind_text(s,1,status.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,p.value("error").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,status.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,QDateTime::currentDateTimeUtc().addSecs(30).toString(Qt::ISODateWithMs).toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);return QJsonObject{{"completed",true}};
    }
    oerr(e,"BAD_REQUEST","unknown outbox method");return {};
}

QJsonObject DataStore::methodAudit(const QString& method,const QJsonObject& p,ProjectError& e){
    if(method=="audit.append"){
        const QString uid=p.value("requesterUserId").toString();if(uid.isEmpty()){oerr(e,"UNAUTHORIZED","requester is required");return {};}audit(uid,p.value("action").toString("UNKNOWN"),p.value("resourceType").toString("SYSTEM"),p.value("resourceId").toString(),p.value("result").toString("SUCCESS"),p.value("detail").toString());return QJsonObject{{"recorded",true}};
    }
    if(method=="audit.query"){
        const QString uid=p.value("requesterUserId").toString();if(!authorize(uid,"audit.view","",e))return {};sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT id,actor_user_id,action,resource_type,resource_id,result,detail,created_at FROM audit_log ORDER BY id DESC LIMIT ?",&s,nullptr)){oerr(e,"INTERNAL","audit query failed");return {};}sqlite3_bind_int(s,1,std::clamp(p.value("limit").toInt(200),1,1000));QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW)out.append(QJsonObject{{"id",integer(s,0)},{"actorUserId",text(s,1)},{"action",text(s,2)},{"resourceType",text(s,3)},{"resourceId",text(s,4)},{"result",text(s,5)},{"detail",text(s,6)},{"createdAt",text(s,7)}});sqlite3_finalize(s);return QJsonObject{{"audit",out}};
    }
    oerr(e,"BAD_REQUEST","unknown audit method");return {};
}









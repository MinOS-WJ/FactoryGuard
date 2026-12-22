#include "data_store.h"
#include "crypto.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

static void oerr(ProjectError& e,const QString& c,const QString& m,bool r=false){e.code=c;e.message=m;e.retryable=r;}
static bool textField(const QString& value,int maxLength,bool required=true){
    return value.size()<=maxLength&&(!required||!value.trimmed().isEmpty());
}
static bool agentId(const QString& value,int maxLength=128){
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9:._-]{1,128}$"));
    return !value.isEmpty()&&value.size()<=maxLength&&pattern.match(value).hasMatch();
}
static bool sha256Hex(const QString& value){
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{64}$"));
    return pattern.match(value).hasMatch();
}
static bool normalizeFactIds(const QJsonValue& value,QJsonArray& output,QString& reason){
    if(!value.isArray()){reason="factIds must be an array";return false;}
    QSet<QString> seen;
    for(const auto& raw:value.toArray()){
        const QString factId=raw.toString();
        if(!agentId(factId,256)){reason="factIds contains an invalid value";return false;}
        if(seen.contains(factId))continue;
        seen.insert(factId);output.append(factId);
    }
    return true;
}
static bool normalizeStringArray(const QJsonValue& value,QJsonArray& output,int maxItems,int maxLength,QString& reason){
    if(!value.isArray()){reason="value must be an array";return false;}
    const QJsonArray values=value.toArray();
    if(values.size()>maxItems){reason="array is too large";return false;}
    for(const auto& raw:values){
        if(!raw.isString()){reason="array values must be strings";return false;}
        const QString item=raw.toString();
        if(!textField(item,maxLength,false)){reason="array value is too long";return false;}
        output.append(item);
    }
    return true;
}
static QJsonValue redactOpsValue(const QJsonValue& value,bool detail){
    if(value.isObject()){
        const QJsonObject object=value.toObject();
        QJsonObject out;
        for(auto it=object.begin();it!=object.end();++it){
            const QString key=it.key().toLower();
            const bool sensitive=!detail&&(key=="hostname"||key=="host_name"||key=="path"||key=="filepath"||key=="file_path"||key=="command"||key=="commandline"||key=="command_line"||key=="cmdline"||key=="pid"||key=="ppid"||key=="executable"||key=="exe"||key=="username"||key=="user"||key=="address"||key=="deviceurl"||key=="device_url");
            if(!sensitive)out.insert(it.key(),redactOpsValue(it.value(),detail));
        }
        return out;
    }
    if(value.isArray()){
        QJsonArray out;for(const auto& item:value.toArray())out.append(redactOpsValue(item,detail));return out;
    }
    return value;
}

static QJsonArray findingFactIds(sqlite3* db,const QString& reportId,const QString& findingId){
    QJsonArray result;sqlite3_stmt* s=nullptr;
    if(sqlite3_prepare_v2(db,"SELECT fact_id FROM agent_report_v2_finding_fact WHERE report_id=? AND finding_id=? ORDER BY ordinal",-1,&s,nullptr)!=SQLITE_OK)return result;
    sqlite3_bind_text(s,1,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,findingId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    while(sqlite3_step(s)==SQLITE_ROW){const auto* v=sqlite3_column_text(s,0);if(v)result.append(QString::fromUtf8(reinterpret_cast<const char*>(v)));}
    sqlite3_finalize(s);return result;
}

QJsonObject DataStore::loadReport(const QString& requesterId,const QString& reportId,ProjectError& e){
    return loadReportWithPermission(requesterId,reportId,"agent.report.view",e);
}
QJsonObject DataStore::loadReportWithPermission(const QString& requesterId,const QString& reportId,
                                                const QString& permission,ProjectError& e){
    if(requesterId.isEmpty()){oerr(e,"UNAUTHORIZED","requester is required");return {};}
    if(!authorize(requesterId,permission,"",e))return {};
    if(!agentId(reportId,128)){oerr(e,"BAD_REQUEST","invalid reportId");return {};}
    sqlite3_stmt* s=nullptr;
    if(!prepare(agentDb_,"SELECT id,agent_run_id,site_id,snapshot_id,report_type,risk_level,summary,status,data_started_at,data_ended_at,published_at,generated_by,coverage_json,report_json FROM agent_report_v2 WHERE id=?",&s,nullptr)){
        oerr(e,"INTERNAL","report query failed");return {};
    }
    sqlite3_bind_text(s,1,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);oerr(e,"NOT_FOUND","report not found");return {};}
    const QString siteId=text(s,2);
    if(!userInSite(requesterId,siteId)){sqlite3_finalize(s);oerr(e,"NOT_FOUND","report not found");return {};}
    const QJsonObject stored=QJsonDocument::fromJson(text(s,13).toUtf8()).object();
    const QJsonObject coverage=QJsonDocument::fromJson(text(s,12).toUtf8()).object();
    QJsonObject out=stored;
    out["id"]=text(s,0);out["runId"]=text(s,1);out["siteId"]=siteId;out["snapshotId"]=text(s,3);
    out["reportType"]=text(s,4);out["riskLevel"]=text(s,5);out["summary"]=text(s,6);out["status"]=text(s,7);
    out["dataStartedAt"]=text(s,8);out["dataEndedAt"]=text(s,9);out["publishedAt"]=text(s,10);
    out["generatedBy"]=text(s,11);out["coverage"]=coverage;
    if(!out.contains("findings"))out["findings"]=QJsonArray();
    if(!out.contains("recommendations"))out["recommendations"]=QJsonArray();
    if(!out.contains("citations"))out["citations"]=QJsonArray();
    sqlite3_finalize(s);return out;
}

QJsonObject DataStore::methodAgent(const QString& method,const QJsonObject& p,ProjectError& e){
    if(method=="agent.run.begin"){
        const QString site=p.value("siteId").toString(),snapshotId=p.value("snapshotId").toString();
        const QString reportType=p.value("reportType").toString("situation"),requester=p.value("requesterUserId").toString();
        const QString idempotencyKey=p.value("idempotencyKey").toString(),requestHash=p.value("requestHash").toString();
        const QString triggerType=p.value("triggerType").toString("MANUAL"),scheduleId=p.value("scheduleId").toString();
        const QString triggerReason=p.value("triggerReason").toString();
        const int triggerSeq=std::max(0,p.value("triggerSeq").toInt(0));
        if(!agentId(site)||!agentId(snapshotId,128)||reportType!="situation"){oerr(e,"BAD_REQUEST","siteId, snapshotId and fixed reportType are required");return {};}
        if((triggerType!="MANUAL"&&triggerType!="SCHEDULED"&&triggerType!="EVENT")||(!scheduleId.isEmpty()&&!agentId(scheduleId))){oerr(e,"BAD_REQUEST","invalid agent trigger metadata");return {};}
        if(triggerType!="SCHEDULED"&&!scheduleId.isEmpty()){oerr(e,"BAD_REQUEST","non-scheduled runs must not include scheduleId");return {};}
        if(triggerType=="SCHEDULED"&&scheduleId.isEmpty()){oerr(e,"BAD_REQUEST","scheduled runs require scheduleId");return {};}
        if(triggerType=="EVENT"&&triggerSeq<=0){oerr(e,"BAD_REQUEST","event-triggered runs require a positive triggerSeq");return {};}
        if(triggerReason.size()>300){oerr(e,"BAD_REQUEST","triggerReason is too long");return {};}
        if(requester.isEmpty()){oerr(e,"UNAUTHORIZED","requester is required");return {};}
        if(!agentId(requester)){oerr(e,"BAD_REQUEST","invalid requesterUserId");return {};}
        if(idempotencyKey.isEmpty()!=requestHash.isEmpty()||(!idempotencyKey.isEmpty()&&(!agentId(idempotencyKey)||idempotencyKey.size()<8||!sha256Hex(requestHash)))){
            oerr(e,"BAD_REQUEST","idempotencyKey and requestHash must be supplied together and be valid");return {};
        }
        if(!authorize(requester,"agent.view",site,e))return {};
        if(!idempotencyKey.isEmpty()){
            if(!exec(agentDb_,"BEGIN IMMEDIATE;",nullptr)){oerr(e,"INTERNAL","agent run transaction failed");return {};}
            sqlite3_stmt* existing=nullptr;
            if(!prepare(agentDb_,"SELECT request_hash,site_id,report_type,status,run_id,report_id,mode,error FROM agent_run_idempotency WHERE requester_user_id=? AND idempotency_key=?",&existing,nullptr)){
                exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","idempotency lookup failed");return {};
            }
            sqlite3_bind_text(existing,1,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            sqlite3_bind_text(existing,2,idempotencyKey.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            const bool found=sqlite3_step(existing)==SQLITE_ROW;
            const QString storedHash=found?text(existing,0):QString();
            const QString storedSite=found?text(existing,1):QString();
            const QString storedType=found?text(existing,2):QString();
            const QString storedStatus=found?text(existing,3):QString();
            const QString storedRunId=found?text(existing,4):QString();
            const QString storedReportId=found?text(existing,5):QString();
            const QString storedMode=found?text(existing,6):QString();
            const QString storedError=found?text(existing,7):QString();
            sqlite3_finalize(existing);
            if(found){
                exec(agentDb_,"ROLLBACK;",nullptr);
                if(storedHash!=requestHash||storedSite!=site||storedType!=reportType){oerr(e,"CONFLICT","idempotency key was reused for a different request");return {};}
                if(storedStatus=="RUNNING"){oerr(e,"CONFLICT","agent run is still in progress",true);return {};}
                if(storedStatus=="FAILED"||storedReportId.isEmpty()){oerr(e,"CONFLICT","idempotency key belongs to a failed agent run; use a new key");return {};}
                if(storedStatus!="COMPLETED"||storedRunId.isEmpty()||(storedMode!="llm"&&storedMode!="rules")){oerr(e,"INTERNAL","stored agent idempotency record is invalid");return {};}
                ProjectError replayError;
                const QJsonObject replayReport=loadReportWithPermission(requester,storedReportId,"agent.view",replayError);
                if(replayError.isError()||replayReport.value("runId").toString()!=storedRunId||
                   replayReport.value("siteId").toString()!=site||
                   replayReport.value("reportType").toString()!=reportType||
                   replayReport.value("generatedBy").toString()!=storedMode){
                    oerr(e,"INTERNAL","stored agent idempotency replay is inconsistent");return {};
                }
                QJsonObject replay{{"runId",storedRunId},{"reportId",storedReportId},{"mode",storedMode},
                                   {"report",replayReport},{"replayed",true}};
                if(!storedError.isEmpty())replay.insert("error",storedError);
                return replay;
            }
            const QString id=newId(),ts=now();sqlite3_stmt* s=nullptr;
            if(!prepare(agentDb_,"INSERT INTO agent_run_idempotency(requester_user_id,idempotency_key,request_hash,site_id,report_type,status,run_id,created_at,updated_at) VALUES(?,?,?,?,?,'RUNNING',?,?,?)",&s,nullptr)){
                exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","idempotency insert failed");return {};
            }
            sqlite3_bind_text(s,1,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,idempotencyKey.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,requestHash.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,reportType.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,7,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,8,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","idempotency insert failed");return {};}sqlite3_finalize(s);
            if(!prepare(agentDb_,"INSERT INTO agent_run(id,schedule_id,trigger_type,status,site_id,snapshot_id,report_type,requester_user_id,started_at,trigger_reason,trigger_seq) VALUES(?,?,?,'RUNNING',?,?,?,?,?,?,?)",&s,nullptr)){
                exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","agent run insert failed");return {};
            }
            sqlite3_bind_text(s,1,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,p.value("scheduleId").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,p.value("triggerType").toString("MANUAL").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,snapshotId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,reportType.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,7,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,8,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,9,triggerReason.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int(s,10,triggerSeq);
            if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","agent run insert failed");return {};}sqlite3_finalize(s);
            if(!exec(agentDb_,"COMMIT;",nullptr)){exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","agent run commit failed");return {};}
            return QJsonObject{{"runId",id},{"siteId",site},{"snapshotId",snapshotId},{"reportType",reportType},{"startedAt",ts},{"replayed",false}};
        }
        const QString id=newId(),ts=now();sqlite3_stmt* s=nullptr;
        if(!prepare(agentDb_,"INSERT INTO agent_run(id,schedule_id,trigger_type,status,site_id,snapshot_id,report_type,requester_user_id,started_at,trigger_reason,trigger_seq) VALUES(?,?,?,'RUNNING',?,?,?,?,?,?,?)",&s,nullptr)){oerr(e,"INTERNAL","agent run insert failed");return {};}
        sqlite3_bind_text(s,1,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,scheduleId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,triggerType.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,snapshotId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,reportType.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,7,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,8,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,9,triggerReason.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int(s,10,triggerSeq);
        const bool inserted=sqlite3_step(s)==SQLITE_DONE;sqlite3_finalize(s);
        if(!inserted){oerr(e,"INTERNAL","agent run insert failed");return {};}
        return QJsonObject{{"runId",id},{"siteId",site},{"snapshotId",snapshotId},{"reportType",reportType},{"startedAt",ts},{"replayed",false}};
    }
    if(method=="agent.run.finish"){
        const QString runId=p.value("runId").toString(),status=p.value("status").toString("DONE"),error=p.value("error").toString();
        const QString requester=p.value("requesterUserId").toString();
        const QString idempotencyKey=p.value("idempotencyKey").toString(),requestHash=p.value("requestHash").toString();
        const QString reportId=p.value("reportId").toString(),mode=p.value("mode").toString();
        if(requester.isEmpty()){oerr(e,"UNAUTHORIZED","requester is required");return {};}
        if(!agentId(runId)||!agentId(requester)||!QSet<QString>{"DONE","DEGRADED","FAILED"}.contains(status)||!textField(error,256,false)){oerr(e,"BAD_REQUEST","invalid run finish payload");return {};}
        if(idempotencyKey.isEmpty()!=requestHash.isEmpty()||(!idempotencyKey.isEmpty()&&(!agentId(idempotencyKey)||idempotencyKey.size()<8||!sha256Hex(requestHash)))){
            oerr(e,"BAD_REQUEST","idempotencyKey and requestHash must be supplied together and be valid");return {};
        }
        if(idempotencyKey.isEmpty()&&(!reportId.isEmpty()||!mode.isEmpty())){oerr(e,"BAD_REQUEST","reportId and mode require an idempotency key");return {};}
        if(!idempotencyKey.isEmpty()){
            if(status=="FAILED"?( !reportId.isEmpty()||!mode.isEmpty()):( !agentId(reportId)||(mode!="llm"&&mode!="rules"))){
                oerr(e,"BAD_REQUEST","completed runs require a reportId and llm/rules mode");return {};
            }
        }
        sqlite3_stmt* owner=nullptr;
        if(!prepare(agentDb_,"SELECT requester_user_id FROM agent_run WHERE id=?",&owner,nullptr)){oerr(e,"INTERNAL","agent run owner query failed");return {};}
        sqlite3_bind_text(owner,1,runId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        const bool owned=sqlite3_step(owner)==SQLITE_ROW&&text(owner,0)==requester;sqlite3_finalize(owner);
        if(!owned){oerr(e,"FORBIDDEN","only the run requester may finish the run");return {};}
        if(!idempotencyKey.isEmpty()){
            if(!exec(agentDb_,"BEGIN IMMEDIATE;",nullptr)){oerr(e,"INTERNAL","agent run finish transaction failed");return {};}
            sqlite3_stmt* s=nullptr;
            if(!prepare(agentDb_,"SELECT request_hash,status,run_id,report_id,mode FROM agent_run_idempotency WHERE requester_user_id=? AND idempotency_key=?",&s,nullptr)){exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","idempotency lookup failed");return {};}
            sqlite3_bind_text(s,1,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,idempotencyKey.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            const bool found=sqlite3_step(s)==SQLITE_ROW;
            const QString storedHash=found?text(s,0):QString(),storedStatus=found?text(s,1):QString();
            const QString storedRunId=found?text(s,2):QString(),storedReportId=found?text(s,3):QString(),storedMode=found?text(s,4):QString();
            sqlite3_finalize(s);
            if(!found||storedRunId!=runId||storedHash!=requestHash){exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"CONFLICT","idempotency key does not match this agent run");return {};}
            if(storedStatus=="COMPLETED"){exec(agentDb_,"ROLLBACK;",nullptr);return QJsonObject{{"runId",storedRunId},{"reportId",storedReportId},{"mode",storedMode},{"finished",true},{"status","COMPLETED"}};}
            if(storedStatus!="RUNNING"){exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"CONFLICT","agent run is already finished by another outcome");return {};}
            if(status!="FAILED"){
                sqlite3_stmt* report=nullptr;
                if(!prepare(agentDb_,"SELECT agent_run_id,generated_by FROM agent_report_v2 WHERE id=?",&report,nullptr)){exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","report lookup failed");return {};}
                sqlite3_bind_text(report,1,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
                const bool reportFound=sqlite3_step(report)==SQLITE_ROW;
                const QString reportRun=reportFound?text(report,0):QString(),generatedBy=reportFound?text(report,1):QString();
                sqlite3_finalize(report);
                if(!reportFound||reportRun!=runId||generatedBy!=mode){exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"BAD_REQUEST","reportId and mode do not match the agent run");return {};}
            }
            s=nullptr;
            if(!prepare(agentDb_,"UPDATE agent_run SET status=?,finished_at=?,error=? WHERE id=? AND requester_user_id=?",&s,nullptr)){exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","agent run finish failed");return {};}
            sqlite3_bind_text(s,1,status.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,error.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,runId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            if(sqlite3_step(s)!=SQLITE_DONE||sqlite3_changes(agentDb_)!=1){sqlite3_finalize(s);exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"NOT_FOUND","agent run not found");return {};}sqlite3_finalize(s);
            const QString idempotencyStatus=status=="FAILED"?"FAILED":"COMPLETED";
            s=nullptr;
            if(!prepare(agentDb_,"UPDATE agent_run_idempotency SET status=?,report_id=?,mode=?,error=?,updated_at=? WHERE requester_user_id=? AND idempotency_key=? AND run_id=? AND status='RUNNING'",&s,nullptr)){exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","idempotency finish failed");return {};}
            sqlite3_bind_text(s,1,idempotencyStatus.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,mode.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,error.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,7,idempotencyKey.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,8,runId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            if(sqlite3_step(s)!=SQLITE_DONE||sqlite3_changes(agentDb_)!=1){sqlite3_finalize(s);exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"CONFLICT","agent run idempotency state changed concurrently",true);return {};}sqlite3_finalize(s);
            if(!exec(agentDb_,"COMMIT;",nullptr)){exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","agent run finish commit failed");return {};}
            return QJsonObject{{"runId",runId},{"reportId",reportId},{"mode",mode},{"finished",true},{"status",idempotencyStatus}};
        }
        sqlite3_stmt* s=nullptr;if(!prepare(agentDb_,"UPDATE agent_run SET status=?,finished_at=?,error=? WHERE id=? AND requester_user_id=?",&s,nullptr)){oerr(e,"INTERNAL","agent run finish failed");return {};}
        sqlite3_bind_text(s,1,status.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,error.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,runId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        const bool updated=sqlite3_step(s)==SQLITE_DONE;sqlite3_finalize(s);
        if(!updated||sqlite3_changes(agentDb_)!=1){oerr(e,"NOT_FOUND","agent run not found");return {};}
        return QJsonObject{{"runId",runId},{"finished",true},{"status",status}};
    }
    if(method=="agent.schedule_due"){
        sqlite3_stmt* s=nullptr;if(!prepare(agentDb_,"SELECT id,site_id,interval_seconds,next_run_at FROM agent_schedule WHERE enabled=1 AND (next_run_at IS NULL OR next_run_at<=?) ORDER BY next_run_at LIMIT 1",&s,nullptr)){oerr(e,"INTERNAL","schedule query failed");return {};}
        sqlite3_bind_text(s,1,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);return QJsonObject{{"due",false}};}
        const QString id=text(s,0),site=text(s,1);const int interval=sqlite3_column_int(s,2);sqlite3_finalize(s);
        const QString next=QDateTime::currentDateTimeUtc().addSecs(interval).toString(Qt::ISODateWithMs);
        if(prepare(agentDb_,"UPDATE agent_schedule SET last_run_at=?,next_run_at=? WHERE id=?",&s,nullptr)){sqlite3_bind_text(s,1,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,next.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);}
        return QJsonObject{{"due",true},{"scheduleId",id},{"siteId",site},{"reportType","situation"},{"triggerType","SCHEDULED"}};
    }
    if(method=="agent.report_create"){
        const QString runId=p.value("runId").toString(),site=p.value("siteId").toString(),snapshotId=p.value("snapshotId").toString();
        const QString requester=p.value("requesterUserId").toString();
        const QString reportType=p.value("reportType").toString(),risk=p.value("riskLevel").toString(),summary=p.value("summary").toString(),generatedBy=p.value("generatedBy").toString();
        if(requester.isEmpty()){oerr(e,"UNAUTHORIZED","requester is required");return {};}
        if(!agentId(requester)||!authorize(requester,"agent.view",site,e))return {};
        if(!agentId(runId)||!agentId(site)||!agentId(snapshotId)||reportType!="situation"||!QSet<QString>{"low","medium","high","critical"}.contains(risk)||!QSet<QString>{"llm","rules"}.contains(generatedBy)||!textField(summary,1000)){
            oerr(e,"BAD_REQUEST","invalid fixed report fields");return {};
        }
        if(!p.value("findings").isArray()||!p.value("recommendations").isArray()||!p.value("citations").isArray()){oerr(e,"BAD_REQUEST","report collections are required");return {};}
        QJsonArray findings,recommendations,citations;QSet<QString> findingIds,citationIds;QString reason;
        if(p.value("findings").toArray().size()>20||p.value("recommendations").toArray().size()>20||p.value("citations").toArray().size()>50){oerr(e,"BAD_REQUEST","report collection exceeds limit");return {};}
        for(const auto& raw:p.value("findings").toArray()){
            const QJsonObject f=raw.toObject();const QSet<QString> keys={"findingId","severity","type","title","detail","factIds"};
            if(!raw.isObject()||f.size()!=keys.size()){oerr(e,"BAD_REQUEST","invalid finding fields");return {};}
            for(auto it=f.begin();it!=f.end();++it)if(!keys.contains(it.key())){oerr(e,"BAD_REQUEST","invalid finding fields");return {};}
            const QString findingId=f.value("findingId").toString(),severity=f.value("severity").toString(),type=f.value("type").toString();
            const QString title=f.value("title").toString(),detail=f.value("detail").toString();
            static const QRegularExpression findingIdPattern(QStringLiteral("^[A-Za-z0-9:_-]{1,80}$"));
            static const QRegularExpression typePattern(QStringLiteral("^[A-Z][A-Z0-9_]{2,63}$"));
            if(!findingIdPattern.match(findingId).hasMatch()||findingIds.contains(findingId)||!QSet<QString>{"low","medium","high","critical"}.contains(severity)||!typePattern.match(type).hasMatch()||!textField(title,200)||!textField(detail,500)){
                oerr(e,"BAD_REQUEST","invalid finding value");return {};
            }
            QJsonArray factIds;if(!normalizeFactIds(f.value("factIds"),factIds,reason)){oerr(e,"BAD_REQUEST",reason);return {};}
            findingIds.insert(findingId);
            findings.append(QJsonObject{{"findingId",findingId},{"severity",severity},{"type",type},{"title",title},{"detail",detail},{"factIds",factIds}});
        }
        for(const auto& raw:p.value("recommendations").toArray()){
            const QJsonObject r=raw.toObject();const QSet<QString> keys={"text","factIds"};
            if(!raw.isObject()||r.size()!=keys.size()){oerr(e,"BAD_REQUEST","invalid recommendation fields");return {};}
            for(auto it=r.begin();it!=r.end();++it)if(!keys.contains(it.key())){oerr(e,"BAD_REQUEST","invalid recommendation fields");return {};}
            const QString textValue=r.value("text").toString();QJsonArray factIds;
            if(!textField(textValue,500)||!normalizeFactIds(r.value("factIds"),factIds,reason)){oerr(e,"BAD_REQUEST","invalid recommendation value");return {};}
            recommendations.append(QJsonObject{{"text",textValue},{"factIds",factIds}});
        }
        for(const auto& raw:p.value("citations").toArray()){
            const QJsonObject c=raw.toObject();const QSet<QString> keys={"factId","label"};
            if(!raw.isObject()||c.size()!=keys.size()){oerr(e,"BAD_REQUEST","invalid citation fields");return {};}
            for(auto it=c.begin();it!=c.end();++it)if(!keys.contains(it.key())){oerr(e,"BAD_REQUEST","invalid citation fields");return {};}
            const QString factId=c.value("factId").toString(),label=c.value("label").toString();
            if(!agentId(factId,256)||citationIds.contains(factId)||!textField(label,200)){oerr(e,"BAD_REQUEST","invalid citation value");return {};}
            citationIds.insert(factId);citations.append(QJsonObject{{"factId",factId},{"label",label}});
        }
        QJsonObject coverage{{"complete",false},{"missingSources",QJsonArray{"coverage-not-supplied"}},{"notes",QJsonArray()}};
        if(p.value("coverage").isObject()){
            const QJsonObject raw=p.value("coverage").toObject();const QSet<QString> keys={"complete","missingSources","notes"};
            if(raw.size()!=keys.size()){oerr(e,"BAD_REQUEST","invalid coverage fields");return {};}
            for(auto it=raw.begin();it!=raw.end();++it)if(!keys.contains(it.key())){oerr(e,"BAD_REQUEST","invalid coverage fields");return {};}
            QJsonArray missing,notes;
            if(!raw.value("complete").isBool()||!normalizeStringArray(raw.value("missingSources"),missing,32,128,reason)||!normalizeStringArray(raw.value("notes"),notes,32,500,reason)){oerr(e,"BAD_REQUEST","invalid coverage value");return {};}
            coverage=QJsonObject{{"complete",raw.value("complete").toBool()},{"missingSources",missing},{"notes",notes}};
        }
        sqlite3_stmt* runScope=nullptr;
        if(!prepare(agentDb_,"SELECT site_id,snapshot_id,report_type,started_at,requester_user_id FROM agent_run WHERE id=?",&runScope,nullptr)){oerr(e,"INTERNAL","agent run query failed");return {};}
        sqlite3_bind_text(runScope,1,runId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(runScope)!=SQLITE_ROW){sqlite3_finalize(runScope);oerr(e,"NOT_FOUND","agent run not found");return {};}
        const QString runSite=text(runScope,0),runSnapshot=text(runScope,1),runType=text(runScope,2),runStarted=text(runScope,3),runRequester=text(runScope,4);sqlite3_finalize(runScope);
        if(runRequester!=requester||runSite!=site||runSnapshot!=snapshotId||runType!=reportType){oerr(e,"FORBIDDEN","report does not match agent run owner or scope");return {};}
        const QString dataStartedAt=p.value("dataStartedAt").toString(runStarted),dataEndedAt=p.value("dataEndedAt").toString(now());
        if(!textField(dataStartedAt,64)||!textField(dataEndedAt,64)){oerr(e,"BAD_REQUEST","invalid report data window");return {};}
        const QString reportId=newId(),publishedAt=now();
        const QJsonObject report{{"schemaVersion","agent-report/v1"},{"reportType",reportType},{"snapshotId",snapshotId},{"riskLevel",risk},{"summary",summary},{"findings",findings},{"recommendations",recommendations},{"citations",citations},{"generatedBy",generatedBy}};
        const QByteArray reportJson=QJsonDocument(report).toJson(QJsonDocument::Compact);
        const QByteArray coverageJson=QJsonDocument(coverage).toJson(QJsonDocument::Compact);
        if(!exec(agentDb_,"BEGIN IMMEDIATE;",nullptr)){oerr(e,"INTERNAL","agent report transaction failed");return {};}
        auto fail=[&](const QString& message){exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL",message);return QJsonObject{};};
        sqlite3_stmt* s=nullptr;
        if(!prepare(agentDb_,"INSERT INTO agent_report_v2(id,agent_run_id,site_id,snapshot_id,report_type,risk_level,summary,status,visibility_scope,data_started_at,data_ended_at,published_at,generated_by,coverage_json,report_json) VALUES(?,?,?,?,?,?,?,'PUBLISHED',?,?,?,?,?,?,?)",&s,nullptr))return fail("report insert failed");
        sqlite3_bind_text(s,1,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,runId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,snapshotId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,reportType.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,risk.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,7,summary.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,8,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,9,dataStartedAt.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,10,dataEndedAt.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,11,publishedAt.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,12,generatedBy.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,13,coverageJson.constData(),coverageJson.size(),SQLITE_TRANSIENT);sqlite3_bind_text(s,14,reportJson.constData(),reportJson.size(),SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);return fail("report insert failed");}sqlite3_finalize(s);
        for(const auto& raw:findings){
            const QJsonObject f=raw.toObject();const QString findingId=f.value("findingId").toString();
            if(!prepare(agentDb_,"INSERT INTO agent_report_v2_finding(report_id,finding_id,site_id,severity,finding_type,status,title,detail,created_at) VALUES(?,?,?,?,?,'OPEN',?,?,?)",&s,nullptr))return fail("finding insert failed");
            sqlite3_bind_text(s,1,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,findingId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,f.value("severity").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,f.value("type").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,f.value("title").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,7,f.value("detail").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,8,publishedAt.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);return fail("finding insert failed");}sqlite3_finalize(s);
            int ordinal=0;for(const auto& factValue:f.value("factIds").toArray()){
                if(!prepare(agentDb_,"INSERT INTO agent_report_v2_finding_fact(report_id,finding_id,fact_id,ordinal) VALUES(?,?,?,?)",&s,nullptr))return fail("finding fact insert failed");
                sqlite3_bind_text(s,1,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,findingId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,factValue.toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int(s,4,ordinal++);
                if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);return fail("finding fact insert failed");}sqlite3_finalize(s);
            }
        }
        int citationOrdinal=0;for(const auto& raw:citations){
            const QJsonObject c=raw.toObject();if(!prepare(agentDb_,"INSERT INTO agent_report_v2_citation(report_id,fact_id,label,ordinal) VALUES(?,?,?,?)",&s,nullptr))return fail("citation insert failed");
            sqlite3_bind_text(s,1,reportId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,c.value("factId").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,c.value("label").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int(s,4,citationOrdinal++);
            if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);return fail("citation insert failed");}sqlite3_finalize(s);
        }
        if(!exec(agentDb_,"COMMIT;",nullptr)){exec(agentDb_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","agent report commit failed");return {};}
        const QString auditActor=runRequester.isEmpty()?"factoryguard-agent":runRequester;
        audit(auditActor,"AGENT_REPORT_CREATE","AGENT_REPORT",reportId,"SUCCESS",QString("run=%1 snapshot=%2 risk=%3 findings=%4 citations=%5").arg(runId,snapshotId,risk).arg(findings.size()).arg(citations.size()));
        emitSituationEvent(site,"AGENT_REPORT_READY",reportId,risk,"agent-report-published",QJsonObject{{"reportId",reportId},{"riskLevel",risk},{"generatedBy",generatedBy},{"findingCount",findings.size()}});
        QJsonObject persistedReport=report;
        persistedReport["id"]=reportId;
        persistedReport["runId"]=runId;
        persistedReport["siteId"]=site;
        persistedReport["status"]="PUBLISHED";
        persistedReport["dataStartedAt"]=dataStartedAt;
        persistedReport["dataEndedAt"]=dataEndedAt;
        persistedReport["publishedAt"]=publishedAt;
        persistedReport["coverage"]=coverage;
        return QJsonObject{{"reportId",reportId},{"runId",runId},{"snapshotId",snapshotId},{"status","PUBLISHED"},{"publishedAt",publishedAt},{"report",persistedReport}};
    }
    if(method=="agent.situation"){
        const QString uid=p.value("requesterUserId").toString();
        const QString site=p.value("siteId").toString();
        if(uid.isEmpty()){oerr(e,"UNAUTHORIZED","requester is required");return {};}
        if(!agentId(uid)){oerr(e,"BAD_REQUEST","invalid requesterUserId");return {};}
        if(!site.isEmpty()&&!agentId(site)){oerr(e,"BAD_REQUEST","invalid siteId");return {};}
        if(!authorize(uid,"agent.view",site,e))return {};
        QString q="SELECT id,site_id FROM agent_report_v2";
        if(!site.isEmpty())q+=" WHERE site_id=?";
        q+=" ORDER BY published_at DESC";
        sqlite3_stmt* s=nullptr;
        if(!prepare(agentDb_,q,&s,nullptr)){oerr(e,"INTERNAL","agent situation query failed");return {};}
        if(!site.isEmpty())sqlite3_bind_text(s,1,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        QString reportId;
        while(sqlite3_step(s)==SQLITE_ROW){
            const QString rowSite=text(s,1);
            if(userInSite(uid,rowSite)){reportId=text(s,0);break;}
        }
        sqlite3_finalize(s);
        if(reportId.isEmpty())return QJsonObject{{"report",QJsonValue::Null}};
        const QJsonObject report=loadReportWithPermission(uid,reportId,"agent.view",e);
        if(e.isError())return {};
        return QJsonObject{{"report",report}};
    }
    if(method=="agent.reports.list"){
        const QString uid=p.value("requesterUserId").toString();
        if(uid.isEmpty()){oerr(e,"UNAUTHORIZED","requester is required");return {};}
        if(!authorize(uid,"agent.report.view","",e))return {};
        sqlite3_stmt* s=nullptr;const QString site=p.value("siteId").toString();if(!site.isEmpty()&&!agentId(site)){oerr(e,"BAD_REQUEST","invalid siteId");return {};}
        if(!site.isEmpty()&&!userInSite(uid,site)){oerr(e,"FORBIDDEN","permission denied");return {};}
        QString q="SELECT id,site_id,snapshot_id,report_type,risk_level,summary,generated_by,published_at FROM agent_report_v2";if(!site.isEmpty())q+=" WHERE site_id=?";q+=" ORDER BY published_at DESC LIMIT ?";
        if(!prepare(agentDb_,q,&s,nullptr)){oerr(e,"INTERNAL","report list failed");return {};}int bound=1;if(!site.isEmpty())sqlite3_bind_text(s,bound++,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int(s,bound,std::clamp(p.value("limit").toInt(50),1,100));
        QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW){const QString rowSite=text(s,1);if(!userInSite(uid,rowSite))continue;out.append(QJsonObject{{"id",text(s,0)},{"siteId",rowSite},{"snapshotId",text(s,2)},{"reportType",text(s,3)},{"riskLevel",text(s,4)},{"summary",text(s,5)},{"generatedBy",text(s,6)},{"publishedAt",text(s,7)}});}sqlite3_finalize(s);return QJsonObject{{"reports",out}};
    }
    if(method=="agent.report.get")return loadReport(p.value("requesterUserId").toString(),p.value("reportId").toString(),e);
    if(method=="agent.findings.list"){
        const QString uid=p.value("requesterUserId").toString();
        if(uid.isEmpty()){oerr(e,"UNAUTHORIZED","requester is required");return {};}
        if(!authorize(uid,"agent.finding.view","",e))return {};
        sqlite3_stmt* s=nullptr;const QString site=p.value("siteId").toString();if(!site.isEmpty()&&!agentId(site)){oerr(e,"BAD_REQUEST","invalid siteId");return {};}
        if(!site.isEmpty()&&!userInSite(uid,site)){oerr(e,"FORBIDDEN","permission denied");return {};}
        QString q="SELECT f.report_id,f.finding_id,f.site_id,f.severity,f.finding_type,f.status,f.title,f.detail,f.created_at,r.published_at FROM agent_report_v2_finding f JOIN agent_report_v2 r ON r.id=f.report_id";if(!site.isEmpty())q+=" WHERE f.site_id=?";q+=" ORDER BY f.created_at DESC LIMIT ?";
        if(!prepare(agentDb_,q,&s,nullptr)){oerr(e,"INTERNAL","finding list failed");return {};}int bound=1;if(!site.isEmpty())sqlite3_bind_text(s,bound++,site.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int(s,bound,std::clamp(p.value("limit").toInt(100),1,200));
        QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW){const QString rowSite=text(s,2);if(!userInSite(uid,rowSite))continue;const QString reportId=text(s,0),findingId=text(s,1);out.append(QJsonObject{{"id",findingId},{"findingId",findingId},{"reportId",reportId},{"siteId",rowSite},{"severity",text(s,3)},{"type",text(s,4)},{"status",text(s,5)},{"title",text(s,6)},{"detail",text(s,7)},{"factIds",findingFactIds(agentDb_,reportId,findingId)},{"createdAt",text(s,8)},{"publishedAt",text(s,9)}});}sqlite3_finalize(s);return QJsonObject{{"findings",out}};
    }
    if(method=="agent.task_upsert"){
        const QSet<QString> allowed={"taskId","runId","requesterUserId","ownerServiceId","taskType","status","pinned","priority","idempotencyKey","siteId"};
        for(auto it=p.begin();it!=p.end();++it)if(!allowed.contains(it.key())){oerr(e,"BAD_REQUEST","unknown agent task field: "+it.key());return {};}
        const QString status=p.value("status").toString("QUEUED"),owner=p.value("ownerServiceId").toString();const int priority=p.value("priority").toInt();
        const QString requester=p.value("requesterUserId").toString();
        if(requester.isEmpty()){oerr(e,"UNAUTHORIZED","requester is required");return {};}
        if(owner!="factoryguard-agent"){oerr(e,"FORBIDDEN","agent tasks are private to the agent service");return {};}
        const QString runCheck=p.value("runId").toString(),siteCheck=p.value("siteId").toString();if(runCheck.isEmpty()||siteCheck.isEmpty()){oerr(e,"BAD_REQUEST","runId and siteId are required");return {};}
        if(!authorize(requester,"agent.view",siteCheck,e))return {};
        sqlite3_stmt* rs=nullptr;if(!prepare(agentDb_,"SELECT site_id,requester_user_id FROM agent_run WHERE id=?",&rs,nullptr)){oerr(e,"INTERNAL","agent run query failed");return {};}sqlite3_bind_text(rs,1,runCheck.toUtf8().constData(),-1,SQLITE_TRANSIENT);if(sqlite3_step(rs)!=SQLITE_ROW||text(rs,0)!=siteCheck||text(rs,1)!=requester){sqlite3_finalize(rs);oerr(e,"FORBIDDEN","agent task does not match run owner or scope");return {};}sqlite3_finalize(rs);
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
        const QString uid=p.value("requesterUserId").toString();
        if(uid.isEmpty()){oerr(e,"UNAUTHORIZED","requester is required");return {};}
        if(!authorize(uid,"ops.server.view","",e))return {};
        const QString siteId=p.value("siteId").toString();
        if(!isRoot(uid)){
            sqlite3_stmt* scope=nullptr;
            if(!prepare(db_,"SELECT 1 FROM user_site_scope WHERE user_id=? LIMIT 1",&scope,nullptr)){oerr(e,"INTERNAL","ops scope query failed");return {};}
            sqlite3_bind_text(scope,1,uid.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            const bool hasScope=sqlite3_step(scope)==SQLITE_ROW;sqlite3_finalize(scope);
            if(!hasScope||(!siteId.isEmpty()&&!userInSite(uid,siteId))){oerr(e,"FORBIDDEN","permission denied");return {};}
        }
        const bool detail=hasPermission(uid,"ops.server.detail");
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT sampled_at,metric_group,payload FROM ops_metric_sample ORDER BY sampled_at DESC LIMIT ?",&s,nullptr)){oerr(e,"INTERNAL","ops metrics query failed");return {};}sqlite3_bind_int(s,1,std::clamp(p.value("limit").toInt(300),1,1000));QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW){QJsonObject item=QJsonDocument::fromJson(text(s,2).toUtf8()).object();item=redactOpsValue(item,detail).toObject();item["sampledAt"]=text(s,0);item["metricGroup"]=text(s,1);out.append(item);}sqlite3_finalize(s);return QJsonObject{{"samples",out}};
    }
    if(method=="ops.alerts.list"){
        const QString uid=p.value("requesterUserId").toString();
        if(!authorize(uid,"ops.server.view","",e)||!authorize(uid,"ops.alert.view","",e))return {};
        QString q="SELECT a.id,a.site_id,a.alert_key,a.severity,a.status,a.message,a.started_at,a.acknowledged_at,a.acknowledged_by FROM ops_alert a";
        QStringList bindings;
        if(!isRoot(uid)){
            sqlite3_stmt* scope=nullptr;
            if(!prepare(db_,"SELECT 1 FROM user_site_scope WHERE user_id=? LIMIT 1",&scope,nullptr)){oerr(e,"INTERNAL","alert scope query failed");return {};}
            sqlite3_bind_text(scope,1,uid.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            const bool hasScope=sqlite3_step(scope)==SQLITE_ROW;sqlite3_finalize(scope);
            if(!hasScope){oerr(e,"FORBIDDEN","permission denied");return {};}
            q+=" JOIN user_site_scope us ON us.site_id=a.site_id AND us.user_id=?";
            bindings.append(uid);
        }
        q+=" WHERE a.status IN ('OPEN','ACKNOWLEDGED')";
        const QString siteId=p.value("siteId").toString();
        if(!siteId.isEmpty()){
            if(!agentId(siteId)){oerr(e,"BAD_REQUEST","invalid siteId");return {};}
            q+=" AND a.site_id=?";
            bindings.append(siteId);
        }
        q+=" ORDER BY CASE a.severity WHEN 'critical' THEN 0 WHEN 'high' THEN 1 WHEN 'warning' THEN 2 ELSE 3 END,a.started_at DESC LIMIT ?";
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,q,&s,nullptr)){oerr(e,"INTERNAL","alert list failed");return {};}
        int index=1;
        for(const QString& binding:bindings)sqlite3_bind_text(s,index++,binding.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_int(s,index,std::clamp(p.value("limit").toInt(100),1,200));
        QJsonArray out;
        while(sqlite3_step(s)==SQLITE_ROW){
            out.append(QJsonObject{{"id",text(s,0)},{"siteId",text(s,1)},{"alertKey",text(s,2)},{"severity",text(s,3)},
                {"status",text(s,4)},{"message",text(s,5)},{"startedAt",text(s,6)},
                {"acknowledgedAt",text(s,7).isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(text(s,7))},
                {"acknowledgedBy",text(s,8).isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(text(s,8))}});
        }
        sqlite3_finalize(s);
        return QJsonObject{{"alerts",out}};
    }
    if(method=="ops.alert.ack"){
        const QString id=p.value("alertId").toString(),uid=p.value("requesterUserId").toString();
        if(!agentId(id)){oerr(e,"BAD_REQUEST","invalid alertId");return {};}
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"SELECT site_id,status FROM ops_alert WHERE id=?",&s,nullptr)){oerr(e,"INTERNAL","alert lookup failed");return {};}
        sqlite3_bind_text(s,1,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);oerr(e,"NOT_FOUND","alert not found");return {};}
        const QString siteId=text(s,0),current=text(s,1);sqlite3_finalize(s);
        if(!authorize(uid,"ops.server.view",siteId,e)||!authorize(uid,"ops.alert.ack",siteId,e))return {};
        if(current=="ACKNOWLEDGED"){oerr(e,"CONFLICT","alert is already acknowledged");return {};}
        if(current!="OPEN"){oerr(e,"CONFLICT","alert is not acknowledgeable");return {};}
        if(!prepare(db_,"UPDATE ops_alert SET status='ACKNOWLEDGED',acknowledged_at=?,acknowledged_by=? WHERE id=? AND status<>'ACKNOWLEDGED'",&s,nullptr)){oerr(e,"INTERNAL","alert update failed");return {};}
        sqlite3_bind_text(s,1,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,2,uid.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,3,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_DONE||sqlite3_changes(db_)!=1){
            sqlite3_finalize(s);oerr(e,"NOT_FOUND","alert not found or no longer acknowledgeable");return {};
        }
        sqlite3_finalize(s);
        audit(uid,"OPS_ALERT_ACK","OPS_ALERT",id,"SUCCESS");
        return QJsonObject{{"acknowledged",true},{"alertId",id},{"siteId",siteId},{"status","ACKNOWLEDGED"}};
    }
    if(method=="ops.alert_rule.command"){
        const QString uid=p.value("requesterUserId").toString();if(!authorize(uid,"ops.alert.manage","",e))return {};
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"INSERT OR REPLACE INTO ops_alert_rule(id,metric_key,comparator,threshold,duration_seconds,severity,enabled) VALUES(?,?,?,?,?,?,?)",&s,nullptr)){oerr(e,"INTERNAL","alert rule update failed");return {};}sqlite3_bind_text(s,1,p.value("id").toString(newId()).toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,p.value("metricKey").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,p.value("comparator").toString(">=").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_double(s,4,p.value("threshold").toDouble());sqlite3_bind_int(s,5,p.value("durationSeconds").toInt(30));sqlite3_bind_text(s,6,p.value("severity").toString("warning").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int(s,7,p.value("enabled").toBool(true)?1:0);sqlite3_step(s);sqlite3_finalize(s);return QJsonObject{{"saved",true}};
    }
    oerr(e,"BAD_REQUEST","unknown ops method");return {};
}

QJsonObject DataStore::methodProvider(const QString& method,const QJsonObject& p,ProjectError& e){
    if(method=="provider.config.get"){
        const QString uid=p.value("requesterUserId").toString();
        const bool agentRuntime=currentCallerModule_=="fg-agent"&&(isRoot(uid)||hasPermission(uid,"agent.view"));
        if(!agentRuntime&&!authorize(uid,"agent.provider.manage","",e))return {};
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT provider_mode,base_url,model,timeout_seconds,max_output_tokens,enabled,secret_cipher IS NOT NULL FROM provider_config LIMIT 1",&s,nullptr)){oerr(e,"INTERNAL","provider config query failed");return {};}if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);return QJsonObject{{"configured",false}};}QJsonObject out{{"configured",true},{"providerMode",text(s,0)},{"baseUrl",text(s,1)},{"model",text(s,2)},{"timeoutSeconds",integer(s,3)},{"maxOutputTokens",integer(s,4)},{"enabled",integer(s,5)==1},{"hasApiKey",integer(s,6)==1}};sqlite3_finalize(s);return out;
    }
    if(method=="provider.config.set"){
        const QString uid=p.value("requesterUserId").toString();if(!authorize(uid,"agent.provider.manage","",e))return {};
        QString derr;QByteArray cipher;if(p.contains("apiKey")&&!p.value("apiKey").toString().isEmpty())cipher=fgSecretProtect(p.value("apiKey").toString().toUtf8(),&derr);
        if(!derr.isEmpty()){oerr(e,"INTERNAL","provider key encryption failed");return {};}
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"INSERT INTO provider_config(id,provider_mode,base_url,model,secret_cipher,timeout_seconds,max_output_tokens,enabled,updated_at) VALUES('provider-default',?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET provider_mode=excluded.provider_mode,base_url=excluded.base_url,model=excluded.model,secret_cipher=CASE WHEN length(excluded.secret_cipher)>0 THEN excluded.secret_cipher ELSE provider_config.secret_cipher END,timeout_seconds=excluded.timeout_seconds,max_output_tokens=excluded.max_output_tokens,enabled=excluded.enabled,updated_at=excluded.updated_at",&s,nullptr)){oerr(e,"INTERNAL","provider config save failed");return {};}
        sqlite3_bind_text(s,1,p.value("providerMode").toString("responses").toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,p.value("baseUrl").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,p.value("model").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(cipher.isEmpty())sqlite3_bind_null(s,4);else sqlite3_bind_blob(s,4,cipher.constData(),cipher.size(),SQLITE_TRANSIENT);sqlite3_bind_int(s,5,p.value("timeoutSeconds").toInt(90));sqlite3_bind_int(s,6,p.value("maxOutputTokens").toInt(4096));sqlite3_bind_int(s,7,p.value("enabled").toBool(false)?1:0);sqlite3_bind_text(s,8,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);oerr(e,"INTERNAL","provider config save failed");return {};}
        sqlite3_finalize(s);
        s=nullptr;
        if(!prepare(db_,"SELECT secret_cipher IS NOT NULL FROM provider_config WHERE id='provider-default'",&s,nullptr)){oerr(e,"INTERNAL","provider config verification failed");return {};}
        const bool hasKey=sqlite3_step(s)==SQLITE_ROW&&sqlite3_column_int(s,0)==1;
        sqlite3_finalize(s);
        audit(uid,"PROVIDER_CONFIG_SET","PROVIDER","provider-default","SUCCESS");
        return QJsonObject{{"saved",true},{"hasApiKey",hasKey}};
    }
    if(method=="provider.secret.get"){
        const QString uid=p.value("requesterUserId").toString();
        const bool agentRuntime=currentCallerModule_=="fg-agent"&&(isRoot(uid)||hasPermission(uid,"agent.view"));
        if(!agentRuntime&&!authorize(uid,"agent.provider.manage","",e))return {};
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT secret_cipher FROM provider_config WHERE id='provider-default' AND enabled=1",&s,nullptr)){oerr(e,"INTERNAL","provider secret query failed");return {};}if(sqlite3_step(s)!=SQLITE_ROW||sqlite3_column_type(s,0)==SQLITE_NULL){sqlite3_finalize(s);oerr(e,"NOT_FOUND","provider key not configured");return {};}const QByteArray cipher(reinterpret_cast<const char*>(sqlite3_column_blob(s,0)),sqlite3_column_bytes(s,0));sqlite3_finalize(s);QString derr;const QByteArray plain=fgSecretUnprotect(cipher,&derr);if(plain.isEmpty()){oerr(e,"INTERNAL","provider key decrypt failed");return {};}audit(uid,"PROVIDER_SECRET_USE","PROVIDER","provider-default","SUCCESS");return QJsonObject{{"secret",QString::fromUtf8(plain)}};
    }
    if(method=="provider.secret.lease"){
        if(currentCallerModule_!="fg-egress"){
            oerr(e,"FORBIDDEN","provider secret lease is reserved for fg-egress");
            return {};
        }
        const QString requestedMode=p.value("providerMode").toString();
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"SELECT provider_mode,secret_cipher FROM provider_config WHERE id='provider-default' AND enabled=1",&s,nullptr)){
            oerr(e,"INTERNAL","provider secret lease failed");
            return {};
        }
        if(sqlite3_step(s)!=SQLITE_ROW||sqlite3_column_type(s,1)==SQLITE_NULL){
            sqlite3_finalize(s);
            oerr(e,"NOT_FOUND","provider key not configured");
            return {};
        }
        const QString configuredMode=text(s,0);
        const QByteArray cipher(reinterpret_cast<const char*>(sqlite3_column_blob(s,1)),sqlite3_column_bytes(s,1));
        sqlite3_finalize(s);
        if(!requestedMode.isEmpty()&&requestedMode!=configuredMode){
            oerr(e,"CONFLICT","provider mode changed");
            return {};
        }
        QString decryptError;
        const QByteArray plain=fgSecretUnprotect(cipher,&decryptError);
        if(plain.isEmpty()){
            oerr(e,"INTERNAL","provider key decrypt failed");
            return {};
        }
        return QJsonObject{{"secret",QString::fromUtf8(plain)},
                           {"providerMode",configuredMode},
                           {"expiresAt",QDateTime::currentDateTimeUtc().addSecs(30).toString(Qt::ISODateWithMs)}};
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
        if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){oerr(e,"INTERNAL","outbox claim transaction failed");return {};}
        sqlite3_stmt* s=nullptr;
        const QString ts=now();
        if(!prepare(db_,"SELECT id,topic,aggregate_type,aggregate_id,payload,idempotency_key,attempts FROM outbox_message WHERE (status='PENDING' OR (status='FAILED' AND topic<>'notification.send')) AND next_retry_at<=? ORDER BY next_retry_at LIMIT 1",&s,nullptr)){
            exec(db_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","outbox query failed");return {};
        }
        sqlite3_bind_text(s,1,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);exec(db_,"COMMIT;",nullptr);return QJsonObject{{"claimed",false}};}
        QJsonObject out{{"claimed",true},{"id",text(s,0)},{"topic",text(s,1)},{"aggregateType",text(s,2)},{"aggregateId",text(s,3)},{"payload",QJsonDocument::fromJson(text(s,4).toUtf8()).object()},{"idempotencyKey",text(s,5)},{"attempts",integer(s,6)+1}};
        sqlite3_finalize(s);
        const QString lease=QDateTime::currentDateTimeUtc().addSecs(60).toString(Qt::ISODateWithMs);
        if(!prepare(db_,"UPDATE outbox_message SET status='CLAIMED',attempts=attempts+1,lease_until=? WHERE id=? AND status IN ('PENDING','FAILED')",&s,nullptr)){
            exec(db_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","outbox claim failed");return {};
        }
        sqlite3_bind_text(s,1,lease.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,out.value("id").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        const bool updated=sqlite3_step(s)==SQLITE_DONE&&sqlite3_changes(db_)==1;sqlite3_finalize(s);
        if(!updated){exec(db_,"ROLLBACK;",nullptr);oerr(e,"CONFLICT","outbox task changed concurrently",true);return {};}
        if(!exec(db_,"COMMIT;",nullptr)){oerr(e,"INTERNAL","outbox claim commit failed");return {};}
        return out;
    }
    if(method=="outbox.complete"){
        const QString id=p.value("id").toString(),status=p.value("status").toString();
        if(!agentId(id)||(status!="SENT"&&status!="FAILED")){oerr(e,"BAD_REQUEST","invalid outbox completion");return {};}
        if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){oerr(e,"INTERNAL","outbox completion transaction failed");return {};}
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"SELECT topic,status FROM outbox_message WHERE id=?",&s,nullptr)){
            exec(db_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","outbox query failed");return {};
        }
        sqlite3_bind_text(s,1,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);exec(db_,"ROLLBACK;",nullptr);oerr(e,"NOT_FOUND","outbox task not found");return {};}
        const QString topic=text(s,0),current=text(s,1);sqlite3_finalize(s);
        if(topic=="notification.send"){exec(db_,"ROLLBACK;",nullptr);oerr(e,"BAD_REQUEST","notification deliveries require notification.delivery.complete");return {};}
        if(current!="CLAIMED"){exec(db_,"ROLLBACK;",nullptr);oerr(e,"CONFLICT","outbox task is not claimed");return {};}
        const QString ts=now(),next=QDateTime::currentDateTimeUtc().addSecs(30).toString(Qt::ISODateWithMs);
        if(!prepare(db_,"UPDATE outbox_message SET status=?,last_error=?,sent_at=CASE WHEN ?='SENT' THEN ? ELSE sent_at END,next_retry_at=? WHERE id=? AND status='CLAIMED'",&s,nullptr)){
            exec(db_,"ROLLBACK;",nullptr);oerr(e,"INTERNAL","outbox complete failed");return {};
        }
        sqlite3_bind_text(s,1,status.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,p.value("error").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,3,status.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,5,next.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,6,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        const bool updated=sqlite3_step(s)==SQLITE_DONE&&sqlite3_changes(db_)==1;sqlite3_finalize(s);
        if(!updated){exec(db_,"ROLLBACK;",nullptr);oerr(e,"CONFLICT","outbox state changed concurrently");return {};}
        if(!exec(db_,"COMMIT;",nullptr)){oerr(e,"INTERNAL","outbox completion commit failed");return {};}
        return QJsonObject{{"completed",true},{"id",id},{"status",status}};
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









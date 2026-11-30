#include "data_store.h"
#include "crypto.h"
#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QJsonArray>
#include <QFile>

QJsonObject DataStore::dispatch(const QString& method,const QJsonObject& params,const QJsonObject&,ProjectError& e){
    try {
        if(method=="ping") return QJsonObject{{"pong",true},{"timestamp",now()}};
        if(method=="version.get") return QJsonObject{{"module","fg-data"},{"version","0.1.0"},{"schemaVersion","1.0"}};
        if(method=="doctor.get") return doctor();
        if(method=="system.bootstrap") return QJsonObject{{"ready",true},{"schemaVersion","1.0"},{"dbPath","factoryguard.db"}};
        if(method=="system.health") return QJsonObject{{"status","READY"},{"sqlite",db_?true:false},{"agentScheduler",agentDb_?true:false}};
        if(method=="system.integrity"){
            if(!isRoot(params.value("requesterUserId").toString())){e.code="FORBIDDEN";e.message="root only";return {};}
            auto check=[&](sqlite3* db)->QString{sqlite3_stmt* s=nullptr;if(!prepare(db,"PRAGMA integrity_check", &s,nullptr))return "prepare_failed";QString value="unknown";if(sqlite3_step(s)==SQLITE_ROW&&sqlite3_column_text(s,0))value=QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(s,0)));sqlite3_finalize(s);return value;};
            return QJsonObject{{"factoryguard",check(db_)},{"agentScheduler",check(agentDb_)}};
        }
        if(method=="system.backup"){
            if(!isRoot(params.value("requesterUserId").toString())){e.code="FORBIDDEN";e.message="root only";return {};}
            QDir().mkpath(dataDir_+"/backups");const QString stamp=QDateTime::currentDateTimeUtc().toString("yyyyMMddHHmmsszzz");
            auto backup=[&](sqlite3* source,const QString& suffix)->bool{sqlite3* destination=nullptr;const QString path=dataDir_+"/backups/"+suffix+"-"+stamp+".db";if(sqlite3_open(path.toUtf8().constData(),&destination)!=SQLITE_OK)return false;sqlite3_backup* b=sqlite3_backup_init(destination,"main",source,"main");if(!b){sqlite3_close(destination);return false;}const int rc=sqlite3_backup_step(b,-1);sqlite3_backup_finish(b);sqlite3_close(destination);return rc==SQLITE_DONE;};
            const bool one=backup(db_,"factoryguard"),two=backup(agentDb_,"agent_scheduler");audit(params.value("requesterUserId").toString(),"SYSTEM_BACKUP","SYSTEM","database","SUCCESS");return QJsonObject{{"factoryguard",one},{"agentScheduler",two},{"backupId",stamp}};
        }        if(method=="auth.bootstrap_status") return methodAuthBootstrapStatus(e);
        if(method=="auth.bootstrap_root") return methodAuthBootstrapRoot(params,e);
        if(method=="auth.login") return methodAuthLogin(params,e);
        if(method=="auth.validate") return methodAuthValidate(params,e);
        if(method=="auth.logout") return methodAuthLogout(params,e);
        if(method.startsWith("authz.")) return methodAuthz(method,params,e);
        if(method.startsWith("user.")) return methodUsers(method,params,e);
        if(method.startsWith("topology.")) return methodTopology(method,params,e);
        if(method.startsWith("event.")) return methodEvents(method,params,e);
        if(method.startsWith("incident.")) return methodIncidents(method,params,e);
        if(method.startsWith("evidence.") || method.startsWith("recording.") || method=="media.timeline") return methodEvidence(method,params,e);
        if(method.startsWith("agent.")) return methodAgent(method,params,e);
        if(method.startsWith("ops.")) return methodOps(method,params,e);
        if(method.startsWith("provider.") || method.startsWith("integration.secret.")) return methodProvider(method,params,e);
        if(method.startsWith("outbox.")) return methodOutbox(method,params,e);
        if(method.startsWith("audit.")) return methodAudit(method,params,e);
        e.code="BAD_REQUEST"; e.message="unknown method: "+method; return {};
    } catch (...) {
        e.code="INTERNAL"; e.message="unexpected fg-data failure"; return {};
    }
}

bool DataStore::selftest(QString* error){
    if(!open(error)) return false;
    ProjectError bootstrapError;
    const auto before=methodAuthBootstrapStatus(bootstrapError);
    if(bootstrapError.isError()||before.value("initialized").toBool()){if(error)*error="fresh database is not uninitialized";return false;}
    ProjectError wrongKeyError;
    methodAuthBootstrapRoot(QJsonObject{{"username","wrong-key-root"},{"displayName","Wrong key"},{"password","StrongTestPassword1!"},{"bootstrapKey","ffffffffffffffffffffffffffffffff"}},wrongKeyError);
    if(wrongKeyError.code!="FORBIDDEN"){if(error)*error="invalid bootstrap key was accepted";return false;}
    bootstrapError=ProjectError{};
    const QJsonObject created=methodAuthBootstrapRoot(QJsonObject{{"username","selftest-root"},{"displayName","Selftest root"},{"password","StrongTestPassword1!"},{"bootstrapKey","0123456789abcdef0123456789abcdef"}},bootstrapError);
    if(bootstrapError.isError()||!created.value("initialized").toBool()){if(error)*error=bootstrapError.message;return false;}
    bootstrapError=ProjectError{};
    const auto after=methodAuthBootstrapStatus(bootstrapError);
    if(bootstrapError.isError()||!after.value("initialized").toBool()){if(error)*error="bootstrap status did not update";return false;}
    bootstrapError=ProjectError{};
    methodAuthBootstrapRoot(QJsonObject{{"username","second-root"},{"displayName","Second root"},{"password","StrongTestPassword2!"},{"bootstrapKey","0123456789abcdef0123456789abcdef"}},bootstrapError);
    if(bootstrapError.code!="CONFLICT"){if(error)*error="second root was accepted";return false;}
    ProjectError loginError;
    const QJsonObject login=methodAuthLogin(QJsonObject{{"username","selftest-root"},{"password","StrongTestPassword1!"}},loginError);
    if(loginError.isError()||!login.contains("sessionToken")){if(error)*error=loginError.message;return false;}
    const QString token=login.value("sessionToken").toString();
    ProjectError validateError;
    const QJsonObject context=methodAuthValidate(QJsonObject{{"token",token}},validateError);
    if(validateError.isError()||!context.value("user").toObject().value("isRoot").toBool()){if(error)*error=validateError.message;return false;}
    ProjectError userCreateError;
    const QJsonObject userCreated=methodUsers("user.create",QJsonObject{
        {"requesterUserId","user-root"},{"username","selftest-operator"},{"displayName","Selftest operator"},
        {"password","StrongOperatorPassword1!"}
    },userCreateError);
    const QString operatorId=userCreated.value("user").toObject().value("id").toString();
    if(userCreateError.isError()||operatorId.isEmpty()){if(error)*error="user create failed: "+userCreateError.message;return false;}
    ProjectError duplicateUserError;
    methodUsers("user.create",QJsonObject{
        {"requesterUserId","user-root"},{"username","selftest-operator"},{"displayName","Duplicate"},
        {"password","StrongOperatorPassword2!"}
    },duplicateUserError);
    if(duplicateUserError.code!="CONFLICT"){if(error)*error="duplicate username was accepted";return false;}
    ProjectError invalidUserError;
    methodUsers("user.create",QJsonObject{
        {"requesterUserId","user-root"},{"username","bad user"},{"displayName","Invalid"},
        {"password","StrongOperatorPassword1!"}
    },invalidUserError);
    if(invalidUserError.code!="BAD_REQUEST"){if(error)*error="invalid username was accepted";return false;}
    ProjectError nonRootManageError;
    methodUsers("user.list",QJsonObject{{"requesterUserId",operatorId}},nonRootManageError);
    if(nonRootManageError.code!="FORBIDDEN"){if(error)*error="non-root user management was accepted";return false;}
    ProjectError unknownPermissionError;
    methodUsers("user.permission.set",QJsonObject{
        {"requesterUserId","user-root"},{"userId",operatorId},{"permissionKeys",QJsonArray{"incident.view","unknown.permission"}}
    },unknownPermissionError);
    if(unknownPermissionError.code!="BAD_REQUEST"){if(error)*error="unknown permission was accepted";return false;}
    ProjectError rootOnlyPermissionError;
    methodUsers("user.permission.set",QJsonObject{
        {"requesterUserId","user-root"},{"userId",operatorId},{"permissionKeys",QJsonArray{"system.user.manage"}}
    },rootOnlyPermissionError);
    if(rootOnlyPermissionError.code!="BAD_REQUEST"){if(error)*error="root-only permission was granted";return false;}
    ProjectError permissionError;
    methodUsers("user.permission.set",QJsonObject{
        {"requesterUserId","user-root"},{"userId",operatorId},{"permissionKeys",QJsonArray{"incident.view","ops.server.view","ops.alert.view","ops.alert.ack"}}
    },permissionError);
    if(permissionError.isError()){if(error)*error="permission grant failed: "+permissionError.message;return false;}
    ProjectError invalidScopeError;
    methodUsers("user.scope.set",QJsonObject{
        {"requesterUserId","user-root"},{"userId",operatorId},{"siteIds",QJsonArray{"site-demo","missing-site"}}
    },invalidScopeError);
    if(invalidScopeError.code!="BAD_REQUEST"){if(error)*error="unknown site scope was accepted";return false;}
    ProjectError scopeError;
    methodUsers("user.scope.set",QJsonObject{
        {"requesterUserId","user-root"},{"userId",operatorId},{"siteIds",QJsonArray{"site-demo"}}
    },scopeError);
    if(scopeError.isError()){if(error)*error="site scope failed: "+scopeError.message;return false;}
    ProjectError authorizationError;
    if(!authorize(operatorId,"incident.view","site-demo",authorizationError)){
        if(error)*error="granted permission did not authorize the selected site";return false;
    }
    ProjectError userListError;
    const QJsonObject users=methodUsers("user.list",QJsonObject{{"requesterUserId","user-root"}},userListError);
    bool operatorProjected=false;
    for(const auto& value:users.value("users").toArray()){
        const QJsonObject user=value.toObject();
        if(user.value("id").toString()==operatorId){
            operatorProjected=user.value("permissions").toArray().contains("incident.view")&&
                user.value("siteIds").toArray().contains("site-demo")&&user.value("authzVersion").toInt()==3;
        }
    }
    if(userListError.isError()||!operatorProjected){if(error)*error="user authorization projection failed";return false;}
    sqlite3_stmt* alertInsert=nullptr;
    if(!prepare(db_,"INSERT INTO ops_alert(id,site_id,alert_key,severity,status,message,started_at) VALUES('alert-selftest','site-demo','cpu_high','warning','OPEN','CPU high',?)",&alertInsert,nullptr)){
        if(error)*error="alert selftest setup failed";return false;
    }
    const QString alertTs=now();
    sqlite3_bind_text(alertInsert,1,alertTs.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    const bool alertInserted=sqlite3_step(alertInsert)==SQLITE_DONE;sqlite3_finalize(alertInsert);
    if(!alertInserted){if(error)*error="alert selftest insert failed";return false;}
    ProjectError alertListError;
    const QJsonObject openAlerts=methodOps("ops.alerts.list",QJsonObject{{"requesterUserId",operatorId}},alertListError);
    const QJsonArray openAlertRows=openAlerts.value("alerts").toArray();
    if(alertListError.isError()||openAlertRows.size()!=1||openAlertRows.first().toObject().value("status").toString()!="OPEN"){
        if(error)*error="scoped open alert list failed: "+alertListError.message;return false;
    }
    ProjectError outsiderCreateError;
    const QJsonObject outsiderCreated=methodUsers("user.create",QJsonObject{
        {"requesterUserId","user-root"},{"username","selftest-outsider"},{"displayName","Selftest outsider"},
        {"password","StrongOutsiderPassword1!"}
    },outsiderCreateError);
    const QString outsiderId=outsiderCreated.value("user").toObject().value("id").toString();
    if(outsiderCreateError.isError()||outsiderId.isEmpty()){if(error)*error="outsider create failed: "+outsiderCreateError.message;return false;}
    ProjectError outsiderPermissionError;
    methodUsers("user.permission.set",QJsonObject{
        {"requesterUserId","user-root"},{"userId",outsiderId},
        {"permissionKeys",QJsonArray{"ops.server.view","ops.alert.view","ops.alert.ack"}}
    },outsiderPermissionError);
    if(outsiderPermissionError.isError()){if(error)*error="outsider permission grant failed: "+outsiderPermissionError.message;return false;}
    ProjectError outsiderListError;
    methodOps("ops.alerts.list",QJsonObject{{"requesterUserId",outsiderId}},outsiderListError);
    if(outsiderListError.code!="FORBIDDEN"){if(error)*error="unscoped alert list was accepted";return false;}
    ProjectError outsiderAckError;
    methodOps("ops.alert.ack",QJsonObject{{"requesterUserId",outsiderId},{"alertId","alert-selftest"}},outsiderAckError);
    if(outsiderAckError.code!="FORBIDDEN"){if(error)*error="unscoped alert acknowledgement was accepted";return false;}
    ProjectError alertAckError;
    const QJsonObject acknowledged=methodOps("ops.alert.ack",QJsonObject{{"requesterUserId",operatorId},{"alertId","alert-selftest"}},alertAckError);
    if(alertAckError.isError()||acknowledged.value("status").toString()!="ACKNOWLEDGED"){
        if(error)*error="alert acknowledgement failed: "+alertAckError.message;return false;
    }
    ProjectError acknowledgedListError;
    const QJsonObject acknowledgedAlerts=methodOps("ops.alerts.list",QJsonObject{{"requesterUserId",operatorId}},acknowledgedListError);
    const QJsonArray acknowledgedAlertRows=acknowledgedAlerts.value("alerts").toArray();
    if(acknowledgedListError.isError()||acknowledgedAlertRows.size()!=1||
       acknowledgedAlertRows.first().toObject().value("status").toString()!="ACKNOWLEDGED"){
        if(error)*error="acknowledged alert list failed: "+acknowledgedListError.message;return false;
    }
    ProjectError duplicateAckError;
    methodOps("ops.alert.ack",QJsonObject{{"requesterUserId","user-root"},{"alertId","alert-selftest"}},duplicateAckError);
    if(duplicateAckError.code!="CONFLICT"){if(error)*error="duplicate alert acknowledgement was accepted";return false;}
    ProjectError missingAckError;
    methodOps("ops.alert.ack",QJsonObject{{"requesterUserId","user-root"},{"alertId","alert-missing"}},missingAckError);
    if(missingAckError.code!="NOT_FOUND"){if(error)*error="missing alert acknowledgement was accepted";return false;}
    ProjectError runError;
    const QJsonObject run=methodAgent("agent.run.begin",QJsonObject{{"siteId","site-demo"},{"snapshotId","snapshot-selftest"},{"reportType","situation"},{"requesterUserId","user-root"}},runError);
    if(runError.isError()||run.value("runId").toString().isEmpty()){if(error)*error="agent run begin failed: "+runError.message;return false;}
    ProjectError reportError;
    const QJsonObject createdReport=methodAgent("agent.report_create",QJsonObject{
        {"runId",run.value("runId")},{"siteId","site-demo"},{"snapshotId","snapshot-selftest"},{"reportType","situation"},
        {"riskLevel","medium"},{"summary","Selftest fixed report"},{"generatedBy","rules"},
        {"findings",QJsonArray{QJsonObject{{"findingId","finding-1"},{"severity","medium"},{"type","OPEN_INCIDENT"},{"title","Open incident"},{"detail","One incident is open."},{"factIds",QJsonArray{"incident:selftest"}}}}},
        {"recommendations",QJsonArray{QJsonObject{{"text","Review the open incident."},{"factIds",QJsonArray{"incident:selftest"}}}}},
        {"citations",QJsonArray{QJsonObject{{"factId","incident:selftest"},{"label","INC-SELFTEST"}}}},
        {"coverage",QJsonObject{{"complete",true},{"missingSources",QJsonArray{}},{"notes",QJsonArray{}}}},
        {"dataStartedAt","2026-11-30T09:00:00.000Z"},{"dataEndedAt","2026-11-30T10:00:00.000Z"}
    },reportError);
    if(reportError.isError()||createdReport.value("reportId").toString().isEmpty()){if(error)*error="agent report create failed: "+reportError.message;return false;}
    ProjectError missingRequesterError;
    methodAgent("agent.report.get",QJsonObject{{"reportId",createdReport.value("reportId")}},missingRequesterError);
    if(missingRequesterError.code!="UNAUTHORIZED"){if(error)*error="agent report read without requester was accepted";return false;}
    ProjectError unauthorizedReportError;
    methodAgent("agent.report.get",QJsonObject{{"requesterUserId",operatorId},{"reportId",createdReport.value("reportId")}},unauthorizedReportError);
    if(unauthorizedReportError.code!="FORBIDDEN"){if(error)*error="agent report read without permission was accepted";return false;}
    ProjectError outsiderAgentPermissionError;
    methodUsers("user.permission.set",QJsonObject{
        {"requesterUserId","user-root"},{"userId",outsiderId},
        {"permissionKeys",QJsonArray{"agent.view","agent.report.view","agent.finding.view"}}
    },outsiderAgentPermissionError);
    if(outsiderAgentPermissionError.isError()){if(error)*error="outsider agent permission grant failed: "+outsiderAgentPermissionError.message;return false;}
    ProjectError outsideSiteReportError;
    methodAgent("agent.report.get",QJsonObject{{"requesterUserId",outsiderId},{"reportId",createdReport.value("reportId")}},outsideSiteReportError);
    if(outsideSiteReportError.code!="NOT_FOUND"){if(error)*error="out-of-site agent report read was accepted";return false;}
    ProjectError outsideSiteFindingsError;
    methodAgent("agent.findings.list",QJsonObject{{"requesterUserId",outsiderId},{"siteId","site-demo"}},outsideSiteFindingsError);
    if(outsideSiteFindingsError.code!="FORBIDDEN"){if(error)*error="out-of-site findings read was accepted";return false;}
    ProjectError getError;
    const QJsonObject report=methodAgent("agent.report.get",QJsonObject{{"requesterUserId","user-root"},{"reportId",createdReport.value("reportId")}},getError);
    if(getError.isError()||report.value("generatedBy").toString()!="rules"||report.value("snapshotId").toString()!="snapshot-selftest"||
       report.value("coverage").toObject().value("complete").toBool()!=true||report.value("findings").toArray().size()!=1||
       report.value("citations").toArray().size()!=1||report.contains("confidence")){
        if(error)*error="agent report round-trip failed";return false;
    }
    ProjectError findingsError;
    const QJsonObject findings=methodAgent("agent.findings.list",QJsonObject{{"requesterUserId","user-root"},{"siteId","site-demo"}},findingsError);
    if(findingsError.isError()||findings.value("findings").toArray().size()!=1){if(error)*error="agent findings list failed";return false;}
    const QJsonObject finding=findings.value("findings").toArray().first().toObject();
    if(finding.value("factIds").toArray().size()!=1||finding.contains("confidence")){if(error)*error="agent finding projection failed";return false;}
    ProjectError legacyError;
    methodAgent("agent.tool_query",QJsonObject{{"tool","incident.list"}},legacyError);
    if(legacyError.code!="BAD_REQUEST"){if(error)*error="legacy agent tool method was not rejected";return false;}
    ProjectError finishError;
    methodAgent("agent.run.finish",QJsonObject{{"runId",run.value("runId")},{"status","DONE"}},finishError);
    if(finishError.isError()){if(error)*error="agent run finish failed: "+finishError.message;return false;}
    return true;
}

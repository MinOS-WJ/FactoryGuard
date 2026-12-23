#include "data_store.h"
#include "crypto.h"
#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QJsonArray>
#include <QFile>
#include <QStringList>
#include <utility>

namespace {
bool supervisorMethodAllowed(const QString& method) {
    return method == "ping" || method == "version.get" || method == "doctor.get"
        || method == "system.health";
}

bool agentMethodAllowed(const QString& method) {
    return method == "ping" || method == "version.get" || method == "doctor.get"
        || method == "auth.context" || method == "authz.check"
        || method == "incident.list" || method == "incident.detail" || method == "incident.assist"
        || method == "source.list" || method == "telemetry.summary.query"
        || method == "risk.trigger.list"
        || method == "topology.graph.query"
        || method == "connector.instance.list"
        || method == "events.recent"
        || method == "provider.config.get" || method == "provider.config.set"
        || method.startsWith("agent.");
}

bool egressMethodAllowed(const QString& method) {
    return method == "ping" || method == "version.get" || method == "doctor.get"
        || method == "provider.secret.lease";
}
}

QJsonObject DataStore::dispatch(const QString& method,const QJsonObject& params,const QJsonObject&,const PeerIdentity& caller,ProjectError& e){
    try {
        if (!caller.trusted) { e.code="FORBIDDEN"; e.message="untrusted internal caller"; return {}; }
        currentCallerModule_ = caller.module;
        if (caller.module == "factoryguard-supervisor" && !supervisorMethodAllowed(method)) {
            e.code="FORBIDDEN"; e.message="supervisor is not allowed to call business methods"; return {};
        }
        if (caller.module != "fg-core" && caller.module != "factoryguard-supervisor"
            && caller.module != "fg-agent" && caller.module != "fg-egress") {
            e.code="FORBIDDEN"; e.message="internal caller is not allowed to use the data socket"; return {};
        }
        if (caller.module == "fg-agent" && !agentMethodAllowed(method)) {
            e.code="FORBIDDEN"; e.message="fg-agent is not allowed to call this data method"; return {};
        }
        if (caller.module == "fg-egress" && !egressMethodAllowed(method)) {
            e.code="FORBIDDEN"; e.message="fg-egress is not allowed to call this data method"; return {};
        }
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
            const QString requesterId=params.value("requesterUserId").toString();
            if(!isRoot(requesterId)){e.code="FORBIDDEN";e.message="root only";return {};}
            const QString backupDir=QDir(dataDir_).filePath("backups");
            if(!QDir().mkpath(backupDir)){
                audit(requesterId,"SYSTEM_BACKUP","SYSTEM","database","FAILED","backup storage unavailable");
                e.code="UNAVAILABLE";e.message="backup storage is unavailable";e.retryable=true;return {};
            }
            const QString stamp=QDateTime::currentDateTimeUtc().toString("yyyyMMddHHmmsszzz");
            QStringList createdPaths;
            auto backup=[&](sqlite3* source,const QString& suffix,QString& failure)->bool{
                sqlite3* destination=nullptr;
                const QString path=QDir(backupDir).filePath(suffix+"-"+stamp+".db");
                int rc=source?SQLITE_OK:SQLITE_MISUSE;
                QString detail=source?QString():QStringLiteral("source database unavailable");
                if(source){
                    rc=sqlite3_open_v2(path.toUtf8().constData(),&destination,SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,nullptr);
                    if(rc!=SQLITE_OK) detail=QString::fromUtf8(sqlite3_errstr(rc));
                }
                if(rc==SQLITE_OK){
                    sqlite3_busy_timeout(destination,5000);
                    sqlite3_backup* handle=sqlite3_backup_init(destination,"main",source,"main");
                    if(!handle){
                        rc=sqlite3_errcode(destination);
                        detail=QString::fromUtf8(sqlite3_errmsg(destination));
                    }else{
                        const int step=sqlite3_backup_step(handle,-1);
                        const int finish=sqlite3_backup_finish(handle);
                        rc=step==SQLITE_DONE?finish:step;
                        if(rc!=SQLITE_OK) detail=QString::fromUtf8(sqlite3_errstr(rc));
                    }
                }
                if(destination) sqlite3_close(destination);
                if(rc!=SQLITE_OK){
                    QFile::remove(path);
                    failure=detail;
                    return false;
                }
                createdPaths.append(path);
                return true;
            };
            QString oneFailure,twoFailure;
            const bool one=backup(db_,"factoryguard",oneFailure);
            const bool two=backup(agentDb_,"agent_scheduler",twoFailure);
            if(!one||!two){
                for(const QString& path:std::as_const(createdPaths)) QFile::remove(path);
                audit(requesterId,"SYSTEM_BACKUP","SYSTEM","database","FAILED",
                      oneFailure.isEmpty()?twoFailure:oneFailure);
                e.code="UNAVAILABLE";e.message="database backup failed";e.retryable=true;
                e.details=QJsonObject{{"factoryguard",one},{"agentScheduler",two}};
                return {};
            }
            audit(requesterId,"SYSTEM_BACKUP","SYSTEM","database","SUCCESS");
            return QJsonObject{{"factoryguard",one},{"agentScheduler",two},{"backupId",stamp}};
        }        if(method.startsWith("source_type.") || method.startsWith("source."))
            return methodSources(method, params, e);
        if(method.startsWith("ingress.")) return methodIngress(method, params, e);
        if(method.startsWith("telemetry.")) return methodTelemetry(method, params, e);
        if(method.startsWith("risk.")) return methodRisk(method, params, e);
        if(method=="auth.bootstrap_status") return methodAuthBootstrapStatus(e);
        if(method=="auth.bootstrap_root") return methodAuthBootstrapRoot(params,e);
        if(method=="auth.login") return methodAuthLogin(params,e);
        if(method=="auth.validate") return methodAuthValidate(params,e);
        if(method=="auth.logout") return methodAuthLogout(params,e);
        if(method=="auth.context" || method=="auth.change_password" || method.startsWith("authz.")) return methodAuthz(method,params,e);
        if(method.startsWith("user.")) return methodUsers(method,params,e);
        if(method == "topology.graph.query" || method == "topology.node.upsert"
           || method == "topology.node.update" || method == "topology.layout.save"
           || method == "topology.edge.upsert" || method == "topology.edge.delete"
           || method == "topology.scenario.upsert" || method == "topology.scenario.disable"
           || method == "topology.scenario_link.upsert" || method == "topology.scenario_link.delete"
           || method == "topology.node.preview" || method == "topology.export" || method == "topology.import")
            return methodTopologyGraph(method, params, e);
        if(method.startsWith("connector.")) return methodConnector(method, params, e);
        if(method.startsWith("events.") || method.startsWith("situation.")
           || method == "agent.event.cursor" || method == "agent.events.list"
           || method == "agent.event_brief.save" || method == "agent.event.ack")
            return methodSituation(method, params, e);
        if(method.startsWith("topology.")) return methodTopology(method,params,e);
        if(method.startsWith("event.")) return methodEvents(method,params,e);
        if(method.startsWith("incident.")) return methodIncidents(method,params,e);
        if(method.startsWith("evidence.") || method.startsWith("recording.") || method=="media.timeline") return methodEvidence(method,params,e);
        if(method.startsWith("agent.")) return methodAgent(method,params,e);
        if(method.startsWith("ops.")) return methodOps(method,params,e);
        if(method.startsWith("provider.") || method.startsWith("integration.secret.")) return methodProvider(method,params,e);
        if(method.startsWith("notification.")) return methodNotification(method,params,e);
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
    ProjectError missingAccountError;
    methodAuthLogin(QJsonObject{{"username","missing-user"},{"password","StrongTestPassword1!"}},missingAccountError);
    if(missingAccountError.code!="UNAUTHORIZED"||missingAccountError.message!="invalid credentials"){if(error)*error="missing account login did not return the uniform credential error";return false;}
    ProjectError wrongPasswordError;
    methodAuthLogin(QJsonObject{{"username","selftest-root"},{"password","WrongTestPassword1!"}},wrongPasswordError);
    if(wrongPasswordError.code!="UNAUTHORIZED"||wrongPasswordError.message!=missingAccountError.message){if(error)*error="wrong password and missing account errors differ";return false;}
    ProjectError loginError;
    const QJsonObject login=methodAuthLogin(QJsonObject{{"username","selftest-root"},{"password","StrongTestPassword1!"}},loginError);
    if(loginError.isError()||!login.contains("sessionToken")){if(error)*error=loginError.message;return false;}
    const QString token=login.value("sessionToken").toString();
    const QString csrf=login.value("csrfToken").toString();
    ProjectError validateError;
    const QJsonObject context=methodAuthValidate(QJsonObject{{"token",token},{"csrfToken",csrf}},validateError);
    if(validateError.isError()||!context.value("user").toObject().value("isRoot").toBool()){if(error)*error=validateError.message;return false;}
    ProjectError wrongCsrfError;
    methodAuthValidate(QJsonObject{{"token",token},{"csrfToken","wrong-csrf-token"}},wrongCsrfError);
    if(wrongCsrfError.code!="FORBIDDEN"){if(error)*error="invalid CSRF token was accepted";return false;}
    ProjectError secondLoginError;
    const QJsonObject secondLogin=methodAuthLogin(QJsonObject{{"username","selftest-root"},{"password","StrongTestPassword1!"}},secondLoginError);
    const QString secondCsrf=secondLogin.value("csrfToken").toString();
    if(secondLoginError.isError()||secondCsrf.isEmpty()){if(error)*error="second session login failed";return false;}
    ProjectError crossSessionCsrfError;
    methodAuthValidate(QJsonObject{{"token",token},{"csrfToken",secondCsrf}},crossSessionCsrfError);
    if(crossSessionCsrfError.code!="FORBIDDEN"){if(error)*error="cross-session CSRF token was accepted";return false;}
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
    ProjectError noOpsPermissionError;
    methodOps("ops.metrics.query",QJsonObject{{"requesterUserId",outsiderId}},noOpsPermissionError);
    if(noOpsPermissionError.code!="FORBIDDEN"){if(error)*error="ops metrics without permission was accepted";return false;}
    ProjectError outsiderPermissionError;
    methodUsers("user.permission.set",QJsonObject{
        {"requesterUserId","user-root"},{"userId",outsiderId},
        {"permissionKeys",QJsonArray{"ops.server.view","ops.alert.view","ops.alert.ack"}}
    },outsiderPermissionError);
    if(outsiderPermissionError.isError()){if(error)*error="outsider permission grant failed: "+outsiderPermissionError.message;return false;}
    ProjectError metricIngestError;
    methodOps("ops.ingest_batch",QJsonObject{
        {"metricGroup","host"},{"sampledAt","2026-11-30T10:00:00.000Z"},
        {"payload",QJsonObject{{"hostname","test-host"},{"path","/var/lib/factoryguard/private"},
                                {"pid",4242},{"cpuPercent",37.5},{"memoryPercent",61.0}}}
    },metricIngestError);
    if(metricIngestError.isError()){if(error)*error="ops metric ingest failed: "+metricIngestError.message;return false;}
    ProjectError unscopedMetricsError;
    methodOps("ops.metrics.query",QJsonObject{{"requesterUserId",outsiderId}},unscopedMetricsError);
    if(unscopedMetricsError.code!="FORBIDDEN"){if(error)*error="unscoped ops metrics query was accepted";return false;}
    ProjectError redactedMetricsError;
    const QJsonObject redactedMetrics=methodOps("ops.metrics.query",QJsonObject{{"requesterUserId",operatorId}},redactedMetricsError);
    const QJsonArray redactedSamples=redactedMetrics.value("samples").toArray();
    if(redactedMetricsError.isError()||redactedSamples.size()!=1){if(error)*error="scoped ops metrics query failed: "+redactedMetricsError.message;return false;}
    const QJsonObject redactedSample=redactedSamples.first().toObject();
    if(redactedSample.contains("hostname")||redactedSample.contains("path")||redactedSample.contains("pid")||
       redactedSample.value("cpuPercent").toDouble()!=37.5){if(error)*error="ops metric field redaction failed";return false;}
    ProjectError detailedMetricsError;
    const QJsonObject detailedMetrics=methodOps("ops.metrics.query",QJsonObject{{"requesterUserId","user-root"}},detailedMetricsError);
    const QJsonArray detailedSamples=detailedMetrics.value("samples").toArray();
    if(detailedMetricsError.isError()||detailedSamples.size()!=1||
       detailedSamples.first().toObject().value("hostname").toString()!="test-host"||
       detailedSamples.first().toObject().value("pid").toInt()!=4242){if(error)*error="root ops metric detail was not preserved";return false;}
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
    ProjectError missingRunRequesterError;
    methodAgent("agent.run.begin",QJsonObject{{"siteId","site-demo"},{"snapshotId","snapshot-selftest"},{"reportType","situation"}},missingRunRequesterError);
    if(missingRunRequesterError.code!="UNAUTHORIZED"){if(error)*error="agent run without requester was accepted";return false;}
    ProjectError outsiderRunError;
    methodAgent("agent.run.begin",QJsonObject{{"siteId","site-demo"},{"snapshotId","snapshot-selftest"},{"reportType","situation"},{"requesterUserId",outsiderId}},outsiderRunError);
    if(outsiderRunError.code!="FORBIDDEN"){if(error)*error="out-of-scope agent run was accepted";return false;}
    const QString runIdempotencyKey=QStringLiteral("agent-run-selftest:1");
    const QString runRequestHash=QString(64,'a');
    const QJsonObject idempotentRunRequest{
        {"siteId","site-demo"},{"snapshotId","snapshot-selftest"},{"reportType","situation"},
        {"requesterUserId","user-root"},{"idempotencyKey",runIdempotencyKey},{"requestHash",runRequestHash}
    };
    ProjectError runError;
    const QJsonObject run=methodAgent("agent.run.begin",idempotentRunRequest,runError);
    if(runError.isError()||run.value("runId").toString().isEmpty()){if(error)*error="agent run begin failed: "+runError.message;return false;}
    ProjectError inFlightRunError;
    methodAgent("agent.run.begin",idempotentRunRequest,inFlightRunError);
    if(inFlightRunError.code!="CONFLICT"||!inFlightRunError.retryable){if(error)*error="in-flight idempotent agent run was duplicated";return false;}
    QJsonObject changedRunRequest=idempotentRunRequest;
    changedRunRequest.insert("requestHash",QString(64,'b'));
    ProjectError changedRunError;
    methodAgent("agent.run.begin",changedRunRequest,changedRunError);
    if(changedRunError.code!="CONFLICT"){if(error)*error="idempotency key was reused for a different agent request";return false;}
    ProjectError nonOwnerFinishError;
    methodAgent("agent.run.finish",QJsonObject{{"runId",run.value("runId")},{"status","DONE"},{"requesterUserId",operatorId}},nonOwnerFinishError);
    if(nonOwnerFinishError.code!="FORBIDDEN"){if(error)*error="non-owner agent run finish was accepted";return false;}
    const QJsonObject reportPayload{
        {"runId",run.value("runId")},{"siteId","site-demo"},{"snapshotId","snapshot-selftest"},{"reportType","situation"},
        {"riskLevel","medium"},{"summary","Selftest fixed report"},{"generatedBy","rules"},
        {"findings",QJsonArray{QJsonObject{{"findingId","finding-1"},{"severity","medium"},{"type","OPEN_INCIDENT"},{"title","Open incident"},{"detail","One incident is open."},{"factIds",QJsonArray{"incident:selftest"}}}}},
        {"recommendations",QJsonArray{QJsonObject{{"text","Review the open incident."},{"factIds",QJsonArray{"incident:selftest"}}}}},
        {"citations",QJsonArray{QJsonObject{{"factId","incident:selftest"},{"label","INC-SELFTEST"}}}},
        {"coverage",QJsonObject{{"complete",true},{"missingSources",QJsonArray{}},{"notes",QJsonArray{}}}},
        {"dataStartedAt","2026-11-30T09:00:00.000Z"},{"dataEndedAt","2026-11-30T10:00:00.000Z"}
    };
    ProjectError missingReportRequesterError;
    methodAgent("agent.report_create",reportPayload,missingReportRequesterError);
    if(missingReportRequesterError.code!="UNAUTHORIZED"){if(error)*error="agent report without requester was accepted";return false;}
    QJsonObject wrongOwnerReport=reportPayload;
    wrongOwnerReport.insert("requesterUserId",outsiderId);
    ProjectError wrongOwnerReportError;
    methodAgent("agent.report_create",wrongOwnerReport,wrongOwnerReportError);
    if(wrongOwnerReportError.code!="FORBIDDEN"){if(error)*error="agent report with mismatched owner was accepted";return false;}
    QJsonObject wrongSnapshotReport=reportPayload;
    wrongSnapshotReport.insert("requesterUserId","user-root");
    wrongSnapshotReport.insert("snapshotId","snapshot-other");
    ProjectError wrongSnapshotReportError;
    methodAgent("agent.report_create",wrongSnapshotReport,wrongSnapshotReportError);
    if(wrongSnapshotReportError.code!="FORBIDDEN"){if(error)*error="agent report with mismatched snapshot was accepted";return false;}
    ProjectError reportError;
    QJsonObject reportRequest=reportPayload;
    reportRequest.insert("requesterUserId","user-root");
    const QJsonObject createdReport=methodAgent("agent.report_create",reportRequest,reportError);
    if(reportError.isError()||createdReport.value("reportId").toString().isEmpty()){if(error)*error="agent report create failed: "+reportError.message;return false;}
    ProjectError situationPermissionError;
    methodUsers("user.permission.set",QJsonObject{
        {"requesterUserId","user-root"},{"userId",operatorId},{"permissionKeys",QJsonArray{"agent.view"}}
    },situationPermissionError);
    if(situationPermissionError.isError()){if(error)*error="agent situation permission grant failed: "+situationPermissionError.message;return false;}
    ProjectError situationError;
    const QJsonObject situation=methodAgent("agent.situation",QJsonObject{
        {"requesterUserId",operatorId},{"siteId","site-demo"}
    },situationError);
    if(situationError.isError()||situation.value("report").toObject().value("id").toString()!=createdReport.value("reportId").toString()){
        if(error)*error="agent situation did not read the scoped latest report: "+situationError.message;return false;
    }
    ProjectError taskMismatchError;
    methodAgent("agent.task_upsert",QJsonObject{
        {"taskId","task-selftest"},{"runId",run.value("runId")},{"siteId","site-demo"},
        {"requesterUserId",outsiderId},{"ownerServiceId","factoryguard-agent"},
        {"taskType","LIVE_SITUATION"},{"status","QUEUED"}
    },taskMismatchError);
    if(taskMismatchError.code!="FORBIDDEN"){if(error)*error="agent task with mismatched owner was accepted";return false;}
    ProjectError taskError;
    methodAgent("agent.task_upsert",QJsonObject{
        {"taskId","task-selftest"},{"runId",run.value("runId")},{"siteId","site-demo"},
        {"requesterUserId","user-root"},{"ownerServiceId","factoryguard-agent"},
        {"taskType","LIVE_SITUATION"},{"status","QUEUED"},{"priority",50}
    },taskError);
    if(taskError.isError()){if(error)*error="agent task upsert failed: "+taskError.message;return false;}
    ProjectError missingRequesterError;
    methodAgent("agent.report.get",QJsonObject{{"reportId",createdReport.value("reportId")}},missingRequesterError);
    if(missingRequesterError.code!="UNAUTHORIZED"){if(error)*error="agent report read without requester was accepted";return false;}
    ProjectError providerSetError;
    const QJsonObject firstProviderSave=methodProvider("provider.config.set",QJsonObject{
        {"requesterUserId","user-root"},{"providerMode","responses"},{"baseUrl","https://provider.invalid"},
        {"model","test-model"},{"apiKey","selftest-secret-never-return"},{"enabled",true}
    },providerSetError);
    if(providerSetError.isError()||!firstProviderSave.value("hasApiKey").toBool()){
        if(error)*error="provider key was not persisted: "+providerSetError.message;return false;
    }
    ProjectError providerUpdateError;
    const QJsonObject retainedProviderSave=methodProvider("provider.config.set",QJsonObject{
        {"requesterUserId","user-root"},{"providerMode","responses"},{"baseUrl","https://provider.invalid"},
        {"model","test-model-updated"},{"enabled",true}
    },providerUpdateError);
    if(providerUpdateError.isError()||!retainedProviderSave.value("hasApiKey").toBool()||
       retainedProviderSave.contains("apiKey")){
        if(error)*error="provider key retention status was not reported correctly";return false;
    }
    ProjectError emptyKeyProviderUpdateError;
    const QJsonObject emptyKeyProviderSave=methodProvider("provider.config.set",QJsonObject{
        {"requesterUserId","user-root"},{"providerMode","responses"},{"baseUrl","https://provider.invalid"},
        {"model","test-model-updated"},{"enabled",true},{"apiKey",""}
    },emptyKeyProviderUpdateError);
    if(emptyKeyProviderUpdateError.isError()||!emptyKeyProviderSave.value("hasApiKey").toBool()||
       emptyKeyProviderSave.contains("apiKey")){
        if(error)*error="an explicitly empty provider key did not preserve the existing encrypted key";return false;
    }
    ProjectError providerGetError;
    const QJsonObject retainedProvider=methodProvider("provider.config.get",QJsonObject{
        {"requesterUserId","user-root"}
    },providerGetError);
    if(providerGetError.isError()||!retainedProvider.value("hasApiKey").toBool()||
       retainedProvider.value("model").toString()!="test-model-updated"||retainedProvider.contains("apiKey")){
        if(error)*error="provider key retention round-trip failed";return false;
    }
    ProjectError providerSecretError;
    const QJsonObject providerSecret=methodProvider("provider.secret.get",QJsonObject{
        {"requesterUserId","user-root"}
    },providerSecretError);
    if(providerSecretError.isError()||providerSecret.value("secret").toString()!="selftest-secret-never-return"||
       providerSecret.contains("apiKey")){
        if(error)*error="provider secret projection does not match the core IPC contract";return false;
    }
    ProjectError providerReplaceError;
    const QJsonObject replacedProviderSave=methodProvider("provider.config.set",QJsonObject{
        {"requesterUserId","user-root"},{"providerMode","chat_completions"},{"baseUrl","https://provider.invalid"},
        {"model","test-model-replaced"},{"apiKey","selftest-secret-replaced"},{"enabled",true}
    },providerReplaceError);
    if(providerReplaceError.isError()||!replacedProviderSave.value("hasApiKey").toBool()||
       replacedProviderSave.contains("apiKey")){
        if(error)*error="provider key replacement status was not reported correctly";return false;
    }
    ProjectError replacedSecretError;
    const QJsonObject replacedProviderSecret=methodProvider("provider.secret.get",QJsonObject{
        {"requesterUserId","user-root"}
    },replacedSecretError);
    if(replacedSecretError.isError()||replacedProviderSecret.value("secret").toString()!="selftest-secret-replaced"||
       replacedProviderSecret.contains("apiKey")){
        if(error)*error="provider key replacement did not round-trip through encrypted storage";return false;
    }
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
    ProjectError unauthorizedDraftError;
    methodNotification("notification.draft.create",QJsonObject{
        {"requesterUserId",operatorId},{"reportId",createdReport.value("reportId")},{"templateId","situation-email/v1"},
        {"recipients",QJsonArray{"ops@example.com"}},{"subject","Selftest situation"},{"body","One incident requires review."},
        {"contentHash",QString(64,'a')},{"idempotencyKey","selftest-notification:1"},
        {"review",QJsonObject{{"status","PASSED"},{"validator","agent-outbound/v1"},{"findings",QJsonArray{QJsonObject{{"code","OUTBOUND_POLICY"},{"severity","info"},{"message","content passed outbound policy"}}}}}}
    },unauthorizedDraftError);
    if(unauthorizedDraftError.code!="FORBIDDEN"){if(error)*error="notification draft without permission was accepted";return false;}
    ProjectError smtpConfigError;
    const QJsonObject smtpConfig=methodNotification("notification.smtp.config.set",QJsonObject{
        {"requesterUserId","user-root"},{"endpoint","smtps://127.0.0.1:8465"},{"from","factoryguard@example.com"},
        {"username","smtp-user"},{"password","selftest-smtp-password-never-audit"},{"recipientDomains",QJsonArray{"example.com"}},
        {"timeoutSeconds",10},{"enabled",true}
    },smtpConfigError);
    if(smtpConfigError.isError()||!smtpConfig.value("hasPassword").toBool()){
        if(error)*error="SMTP configuration setup failed: "+smtpConfigError.message;return false;
    }
    ProjectError smtpConfigGetError;
    const QJsonObject smtpConfigView=methodNotification("notification.smtp.config.get",QJsonObject{{"requesterUserId","user-root"}},smtpConfigGetError);
    if(smtpConfigGetError.isError()||!smtpConfigView.value("hasPassword").toBool()||smtpConfigView.contains("password")||
       smtpConfigView.contains("passwordCipher")||smtpConfigView.value("recipientDomains").toArray().size()!=1){
        if(error)*error="SMTP configuration secret projection failed";return false;
    }
    ProjectError notificationPermissionError;
    methodUsers("user.permission.set",QJsonObject{
        {"requesterUserId","user-root"},{"userId",operatorId},
        {"permissionKeys",QJsonArray{"agent.view","agent.report.view","agent.notification.draft","agent.notification.send","integration.smtp.send"}}
    },notificationPermissionError);
    if(notificationPermissionError.isError()){if(error)*error="notification permission grant failed: "+notificationPermissionError.message;return false;}
    ProjectError disallowedRecipientError;
    methodNotification("notification.draft.create",QJsonObject{
        {"requesterUserId",operatorId},{"reportId",createdReport.value("reportId")},{"templateId","situation-email/v1"},
        {"recipients",QJsonArray{"ops@outside.invalid"}},{"subject","Selftest situation"},{"body","One incident requires review."},
        {"contentHash",QString(64,'a')},{"idempotencyKey","selftest-notification:bad-domain"},
        {"review",QJsonObject{{"status","PASSED"},{"validator","agent-outbound/v1"},{"findings",QJsonArray{QJsonObject{{"code","OUTBOUND_POLICY"},{"severity","info"},{"message","content passed outbound policy"}}}}}}
    },disallowedRecipientError);
    if(disallowedRecipientError.code!="BAD_REQUEST"){if(error)*error="notification recipient outside allow-list was accepted";return false;}
    ProjectError notificationDraftError;
    const QJsonObject notificationDraft=methodNotification("notification.draft.create",QJsonObject{
        {"requesterUserId",operatorId},{"reportId",createdReport.value("reportId")},{"templateId","situation-email/v1"},
        {"recipients",QJsonArray{"ops@example.com"}},{"subject","Selftest situation"},{"body","One incident requires review."},
        {"contentHash",QString(64,'a')},{"idempotencyKey","selftest-notification:1"},
        {"review",QJsonObject{{"status","PASSED"},{"validator","agent-outbound/v1"},{"findings",QJsonArray{QJsonObject{{"code","OUTBOUND_POLICY"},{"severity","info"},{"message","content passed outbound policy"}}}}}}
    },notificationDraftError);
    if(notificationDraftError.isError()||notificationDraft.value("confirmationToken").toString().isEmpty()||
       notificationDraft.value("status").toString()!="DRAFT"){
        if(error)*error="notification draft creation failed: "+notificationDraftError.message;return false;
    }
    ProjectError notificationGetError;
    const QJsonObject notificationView=methodNotification("notification.draft.get",QJsonObject{
        {"requesterUserId",operatorId},{"draftId",notificationDraft.value("draftId")}
    },notificationGetError);
    if(notificationGetError.isError()||notificationView.contains("confirmationToken")||notificationView.contains("confirmationTokenHash")||
       notificationView.value("recipients").toArray().size()!=1||notificationView.value("body").toString().isEmpty()){
        if(error)*error="notification draft projection failed";return false;
    }
    ProjectError wrongHashError;
    methodNotification("notification.confirm",QJsonObject{
        {"requesterUserId",operatorId},{"draftId",notificationDraft.value("draftId")},{"contentHash",QString(64,'b')},
        {"confirmationToken",notificationDraft.value("confirmationToken")},{"idempotencyKey","selftest-notification:confirm-wrong-hash"}
    },wrongHashError);
    if(wrongHashError.code!="FORBIDDEN"){if(error)*error="notification confirmation with wrong hash was accepted";return false;}
    ProjectError wrongTokenError;
    methodNotification("notification.confirm",QJsonObject{
        {"requesterUserId",operatorId},{"draftId",notificationDraft.value("draftId")},{"contentHash",QString(64,'a')},
        {"confirmationToken",QString(43,'x')},{"idempotencyKey","selftest-notification:confirm-wrong-token"}
    },wrongTokenError);
    if(wrongTokenError.code!="FORBIDDEN"){if(error)*error="notification confirmation with wrong token was accepted";return false;}
    ProjectError confirmError;
    const QJsonObject confirmed=methodNotification("notification.confirm",QJsonObject{
        {"requesterUserId",operatorId},{"draftId",notificationDraft.value("draftId")},{"contentHash",QString(64,'a')},
        {"confirmationToken",notificationDraft.value("confirmationToken")},{"idempotencyKey","selftest-notification:confirm"}
    },confirmError);
    if(confirmError.isError()||confirmed.value("status").toString()!="CONFIRMED"||!confirmed.value("queued").toBool()){
        if(error)*error="notification confirmation failed: "+confirmError.message;return false;
    }
    ProjectError replayError;
    methodNotification("notification.confirm",QJsonObject{
        {"requesterUserId",operatorId},{"draftId",notificationDraft.value("draftId")},{"contentHash",QString(64,'a')},
        {"confirmationToken",notificationDraft.value("confirmationToken")},{"idempotencyKey","selftest-notification:confirm-replay"}
    },replayError);
    if(replayError.code!="CONFLICT"){if(error)*error="notification confirmation replay was accepted";return false;}
    ProjectError expiringDraftError;
    const QJsonObject expiringDraft=methodNotification("notification.draft.create",QJsonObject{
        {"requesterUserId",operatorId},{"reportId",createdReport.value("reportId")},{"templateId","situation-email/v1"},
        {"recipients",QJsonArray{"ops@example.com"}},{"subject","Selftest expired situation"},{"body","One incident requires review."},
        {"contentHash",QString(64,'c')},{"idempotencyKey","selftest-notification:expired-create"},
        {"review",QJsonObject{{"status","PASSED"},{"validator","agent-outbound/v1"},{"findings",QJsonArray{QJsonObject{{"code","OUTBOUND_POLICY"},{"severity","info"},{"message","content passed outbound policy"}}}}}}
    },expiringDraftError);
    if(expiringDraftError.isError()){
        if(error)*error="expired draft setup failed: "+expiringDraftError.message;return false;
    }
    sqlite3_stmt* expiryStatement=nullptr;
    if(!prepare(db_,"UPDATE notification_draft SET expires_at='2000-01-01T00:00:00.000Z' WHERE id=?",&expiryStatement,nullptr)){
        if(error)*error="expired draft setup update failed";return false;
    }
    sqlite3_bind_text(expiryStatement,1,expiringDraft.value("draftId").toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);
    const bool expiryUpdated=sqlite3_step(expiryStatement)==SQLITE_DONE&&sqlite3_changes(db_)==1;
    sqlite3_finalize(expiryStatement);
    if(!expiryUpdated){if(error)*error="expired draft setup did not update one row";return false;}
    ProjectError expiredConfirmError;
    methodNotification("notification.confirm",QJsonObject{
        {"requesterUserId",operatorId},{"draftId",expiringDraft.value("draftId")},{"contentHash",QString(64,'c')},
        {"confirmationToken",expiringDraft.value("confirmationToken")},{"idempotencyKey","selftest-notification:expired-confirm"}
    },expiredConfirmError);
    if(expiredConfirmError.code!="CONFLICT"){if(error)*error="expired notification draft was confirmed";return false;}
    if(!exec(db_,"UPDATE outbox_message SET status='SENT',sent_at=created_at WHERE topic<>'notification.send';",nullptr)){
        if(error)*error="notification outbox isolation setup failed";return false;
    }
    ProjectError deliveryClaimError;
    const QJsonObject deliveryClaim=methodOutbox("outbox.claim",QJsonObject{},deliveryClaimError);
    if(deliveryClaimError.isError()||!deliveryClaim.value("claimed").toBool()||deliveryClaim.value("topic").toString()!="notification.send"||
       deliveryClaim.value("aggregateId").toString()!=notificationDraft.value("draftId").toString()||
       deliveryClaim.value("payload").toObject().size()!=1){
        if(error)*error="notification outbox claim failed: "+deliveryClaimError.message;return false;
    }
    ProjectError duplicateClaimError;
    const QJsonObject duplicateClaim=methodOutbox("outbox.claim",QJsonObject{},duplicateClaimError);
    if(duplicateClaimError.isError()||duplicateClaim.value("claimed").toBool()){
        if(error)*error="CLAIMED notification was exposed for a duplicate send";return false;
    }
    ProjectError notificationDeliveryError;
    const QJsonObject notificationDelivery=methodNotification("notification.delivery.get",QJsonObject{
        {"outboxId",deliveryClaim.value("id")}
    },notificationDeliveryError);
    if(notificationDeliveryError.isError()||notificationDelivery.value("draftId").toString()!=notificationDraft.value("draftId").toString()||
       notificationDelivery.value("subject").toString()!="Selftest situation"||notificationDelivery.value("body").toString()!="One incident requires review."||
       notificationDelivery.value("smtp").toObject().value("password").toString()!="selftest-smtp-password-never-audit"){
        if(error)*error="notification delivery projection failed: "+notificationDeliveryError.message;return false;
    }
    ProjectError genericCompleteError;
    methodOutbox("outbox.complete",QJsonObject{{"id",deliveryClaim.value("id")},{"status","SENT"}},genericCompleteError);
    if(genericCompleteError.code!="BAD_REQUEST"){if(error)*error="notification outbox accepted generic completion";return false;}
    ProjectError deliveryCompleteError;
    const QJsonObject deliveryComplete=methodNotification("notification.delivery.complete",QJsonObject{
        {"outboxId",deliveryClaim.value("id")},{"status","SENT"}
    },deliveryCompleteError);
    if(deliveryCompleteError.isError()||deliveryComplete.value("status").toString()!="SENT"){
        if(error)*error="notification delivery completion failed: "+deliveryCompleteError.message;return false;
    }
    ProjectError duplicateCompleteError;
    methodNotification("notification.delivery.complete",QJsonObject{{"outboxId",deliveryClaim.value("id")},{"status","SENT"}},duplicateCompleteError);
    if(duplicateCompleteError.code!="CONFLICT"){if(error)*error="notification delivery completion replay was accepted";return false;}
    ProjectError sentDraftError;
    const QJsonObject sentDraft=methodNotification("notification.draft.get",QJsonObject{
        {"requesterUserId",operatorId},{"draftId",notificationDraft.value("draftId")}
    },sentDraftError);
    if(sentDraftError.isError()||sentDraft.value("status").toString()!="SENT"){if(error)*error="notification sent state was not persisted";return false;}
    ProjectError notificationAuditError;
    const QJsonObject notificationAudit=methodAudit("audit.query",QJsonObject{{"requesterUserId","user-root"},{"limit",1000}},notificationAuditError);
    if(notificationAuditError.isError()){if(error)*error="notification audit query failed";return false;}
    for(const auto& value:notificationAudit.value("audit").toArray()){
        const QString detail=value.toObject().value("detail").toString();
        if(detail.contains("ops@example.com")||detail.contains("One incident requires review.")||
           detail.contains(notificationDraft.value("confirmationToken").toString())||detail.contains("selftest-smtp-password-never-audit")){
            if(error)*error="notification audit leaked sensitive content";return false;
        }
    }
    ProjectError legacyError;
    methodAgent("agent.tool_query",QJsonObject{{"tool","incident.list"}},legacyError);
    if(legacyError.code!="BAD_REQUEST"){if(error)*error="legacy agent tool method was not rejected";return false;}
    ProjectError finishError;
    methodAgent("agent.run.finish",QJsonObject{
        {"runId",run.value("runId")},{"status","DONE"},{"requesterUserId","user-root"},
        {"idempotencyKey",runIdempotencyKey},{"requestHash",runRequestHash},
        {"reportId",createdReport.value("reportId")},{"mode","rules"}
    },finishError);
    if(finishError.isError()){if(error)*error="agent run finish failed: "+finishError.message;return false;}
    ProjectError replayRunError;
    const QJsonObject replayedRun=methodAgent("agent.run.begin",idempotentRunRequest,replayRunError);
    if(replayRunError.isError()||!replayedRun.value("replayed").toBool()||
       replayedRun.value("runId").toString()!=run.value("runId").toString()||
       replayedRun.value("reportId").toString()!=createdReport.value("reportId").toString()||
       replayedRun.value("mode").toString()!="rules"||
       replayedRun.value("report").toObject().value("id").toString()!=createdReport.value("reportId").toString()||
       replayedRun.value("report").toObject().value("runId").toString()!=run.value("runId").toString()||
       replayedRun.value("report").toObject().value("generatedBy").toString()!="rules"){
        if(error)*error="completed agent idempotency replay failed: "+replayRunError.message;return false;
    }
    ProjectError replayPermissionResetError;
    methodUsers("user.permission.set",QJsonObject{
        {"requesterUserId","user-root"},{"userId",operatorId},{"permissionKeys",QJsonArray{"agent.view"}}
    },replayPermissionResetError);
    if(replayPermissionResetError.isError()){
        if(error)*error="agent.view-only replay permission reset failed: "+replayPermissionResetError.message;return false;
    }
    const QString operatorRunKey=QStringLiteral("agent-run-selftest:operator");
    const QString operatorRequestHash=QString(64,'c');
    const QJsonObject operatorRunRequest{
        {"siteId","site-demo"},{"snapshotId","snapshot-operator"},{"reportType","situation"},
        {"requesterUserId",operatorId},{"idempotencyKey",operatorRunKey},{"requestHash",operatorRequestHash}
    };
    ProjectError operatorRunError;
    const QJsonObject operatorRun=methodAgent("agent.run.begin",operatorRunRequest,operatorRunError);
    if(operatorRunError.isError()||operatorRun.value("runId").toString().isEmpty()){
        if(error)*error="agent.view-only replay fixture run failed: "+operatorRunError.message;return false;
    }
    QJsonObject operatorReportRequest=reportPayload;
    operatorReportRequest.insert("runId",operatorRun.value("runId"));
    operatorReportRequest.insert("requesterUserId",operatorId);
    operatorReportRequest.insert("snapshotId","snapshot-operator");
    ProjectError operatorReportError;
    const QJsonObject operatorReport=methodAgent("agent.report_create",operatorReportRequest,operatorReportError);
    if(operatorReportError.isError()||operatorReport.value("reportId").toString().isEmpty()){
        if(error)*error="agent.view-only replay report create failed: "+operatorReportError.message;return false;
    }
    ProjectError operatorFinishError;
    methodAgent("agent.run.finish",QJsonObject{
        {"runId",operatorRun.value("runId")},{"status","DONE"},{"requesterUserId",operatorId},
        {"idempotencyKey",operatorRunKey},{"requestHash",operatorRequestHash},
        {"reportId",operatorReport.value("reportId")},{"mode","rules"}
    },operatorFinishError);
    if(operatorFinishError.isError()){if(error)*error="agent.view-only replay finish failed: "+operatorFinishError.message;return false;}
    ProjectError operatorReplayError;
    const QJsonObject operatorReplay=methodAgent("agent.run.begin",operatorRunRequest,operatorReplayError);
    if(operatorReplayError.isError()||!operatorReplay.value("replayed").toBool()||
       operatorReplay.value("report").toObject().value("id").toString()!=operatorReport.value("reportId").toString()){
        if(error)*error="agent.view-only owner could not replay its report";return false;
    }
    ProjectError operatorReportReadError;
    methodAgent("agent.report.get",QJsonObject{{"requesterUserId",operatorId},{"reportId",operatorReport.value("reportId")}},operatorReportReadError);
    if(operatorReportReadError.code!="FORBIDDEN"){if(error)*error="agent.view-only replay widened ordinary report read permission";return false;}
    PeerIdentity coreIdentity;coreIdentity.module="fg-core";coreIdentity.trusted=true;
    ProjectError backupError;
    const QJsonObject backup=dispatch("system.backup",QJsonObject{{"requesterUserId","user-root"}},{},coreIdentity,backupError);
    const QString backupId=backup.value("backupId").toString();
    const QString backupDir=QDir(dataDir_).filePath("backups");
    if(backupError.isError()||!backup.value("factoryguard").toBool()||!backup.value("agentScheduler").toBool()||backupId.isEmpty()||
       !QFile::exists(QDir(backupDir).filePath("factoryguard-"+backupId+".db"))||
       !QFile::exists(QDir(backupDir).filePath("agent_scheduler-"+backupId+".db"))){
        if(error)*error="system backup round-trip failed: "+backupError.message;return false;
    }
    if(!QDir(backupDir).removeRecursively()){if(error)*error="backup selftest cleanup failed";return false;}
    QFile backupBlocker(backupDir);
    if(!backupBlocker.open(QIODevice::WriteOnly)){if(error)*error="backup failure fixture setup failed";return false;}
    ProjectError failedBackupError;
    const QJsonObject failedBackup=dispatch("system.backup",QJsonObject{{"requesterUserId","user-root"}},{},coreIdentity,failedBackupError);
    backupBlocker.close();
    QFile::remove(backupDir);
    if(!failedBackup.isEmpty()||failedBackupError.code!="UNAVAILABLE"||!failedBackupError.retryable){
        if(error)*error="backup storage failure was returned as success";return false;
    }
    ProjectError failedBackupAuditError;
    const QJsonObject backupAudit=methodAudit("audit.query",QJsonObject{{"requesterUserId","user-root"},{"limit",1000}},failedBackupAuditError);
    bool failedBackupAudited=false;
    for(const auto& value:backupAudit.value("audit").toArray()){
        const QJsonObject entry=value.toObject();
        if(entry.value("action").toString()=="SYSTEM_BACKUP"&&entry.value("result").toString()=="FAILED") failedBackupAudited=true;
    }
    if(failedBackupAuditError.isError()||!failedBackupAudited){if(error)*error="failed backup was not audited";return false;}
    PeerIdentity supervisorIdentity;supervisorIdentity.module="factoryguard-supervisor";supervisorIdentity.trusted=true;
    PeerIdentity untrustedIdentity;untrustedIdentity.module="fg-core";untrustedIdentity.trusted=false;
    ProjectError untrustedDispatchError;
    dispatch("ping",{}, {},untrustedIdentity,untrustedDispatchError);
    if(untrustedDispatchError.code!="FORBIDDEN"){if(error)*error="untrusted IPC caller reached dispatch";return false;}
    ProjectError supervisorBusinessError;
    dispatch("agent.report.get",QJsonObject{{"requesterUserId","user-root"}}, {},supervisorIdentity,supervisorBusinessError);
    if(supervisorBusinessError.code!="FORBIDDEN"){if(error)*error="supervisor called an agent business method";return false;}
    ProjectError supervisorPingError;
    const QJsonObject supervisorPing=dispatch("ping",{}, {},supervisorIdentity,supervisorPingError);
    if(supervisorPingError.isError()||!supervisorPing.value("pong").toBool()){if(error)*error="supervisor lifecycle ping failed";return false;}
    ProjectError supervisorDoctorError;
    const QJsonObject supervisorDoctor=dispatch("doctor.get",{}, {},supervisorIdentity,supervisorDoctorError);
    if(supervisorDoctorError.isError()||supervisorDoctor.value("status").toString()!="READY"){
        if(error)*error="supervisor doctor.get failed: "+supervisorDoctorError.message;return false;
    }
    ProjectError supervisorHealthError;
    const QJsonObject supervisorHealth=dispatch("system.health",{}, {},supervisorIdentity,supervisorHealthError);
    if(supervisorHealthError.isError()||supervisorHealth.value("status").toString()!="READY"){
        if(error)*error="supervisor system.health failed: "+supervisorHealthError.message;return false;
    }
    ProjectError coreDispatchError;
    dispatch("version.get",{}, {},coreIdentity,coreDispatchError);
    if(coreDispatchError.isError()){if(error)*error="trusted fg-core dispatch failed";return false;}
    return true;
}

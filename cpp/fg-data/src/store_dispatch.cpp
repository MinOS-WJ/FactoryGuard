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
    return true;
}

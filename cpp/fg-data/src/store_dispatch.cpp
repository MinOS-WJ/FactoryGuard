#include "data_store.h"
#include "crypto.h"
#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QJsonArray>
#include <QFile>
#include <windows.h>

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
        }        if(method=="auth.login") return methodAuthLogin(params,e);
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
    if (qgetenv("FG_ROOT_PASSWORD").isEmpty()) { QByteArray generated; if(!fgRandomBytes(generated,24)){if(error)*error="selftest password generation failed";return false;} qputenv("FG_ROOT_PASSWORD", generated.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals)); }
    if(!open(error)) return false;
    sqlite3_stmt* s=nullptr;
    if(!prepare(db_,"SELECT COUNT(*) FROM app_user WHERE is_root=1",&s,error)) return false;
    if(sqlite3_step(s)!=SQLITE_ROW || sqlite3_column_int(s,0)!=1){sqlite3_finalize(s);if(error)*error="root uniqueness seed failed";return false;}
    sqlite3_finalize(s);
    const QString ts=now();
    QString q="INSERT INTO app_user(id,username,display_name,password_hash,status,is_root,authz_version,must_change_password,created_at,updated_at)"
              " VALUES('user-root-2','root2','second root','x','ACTIVE',1,1,0,?,?)";
    sqlite3_stmt* ins=nullptr; if(!prepare(db_,q,&ins,error)) return false;
    sqlite3_bind_text(ins,1,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(ins,2,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    const int rc=sqlite3_step(ins); sqlite3_finalize(ins);
    if(rc==SQLITE_DONE){if(error)*error="second root was accepted";return false;}
    sqlite3_stmt* guard=nullptr;if(!prepare(db_,"UPDATE app_user SET status='DISABLED' WHERE is_root=1",&guard,error))return false;if(sqlite3_step(guard)==SQLITE_DONE){sqlite3_finalize(guard);if(error)*error="root was disabled";return false;}sqlite3_finalize(guard);
    if(!prepare(db_,"DELETE FROM app_user WHERE is_root=1",&guard,error))return false;if(sqlite3_step(guard)==SQLITE_DONE){sqlite3_finalize(guard);if(error)*error="root was deleted";return false;}sqlite3_finalize(guard);
    ProjectError e; QByteArray pwd=qgetenv("FG_ROOT_PASSWORD");
    QJsonObject p{{"username","root"},{"password",QString::fromUtf8(pwd)}};
    QJsonObject login=methodAuthLogin(p,e); if(e.isError()||!login.contains("sessionToken")){if(error)*error=e.message;return false;}
    const QString token=login.value("sessionToken").toString(); QJsonObject v=methodAuthValidate(QJsonObject{{"token",token}},e);
    if(e.isError()||!v.value("user").toObject().value("isRoot").toBool()){if(error)*error=e.message;return false;}
    return true;
}








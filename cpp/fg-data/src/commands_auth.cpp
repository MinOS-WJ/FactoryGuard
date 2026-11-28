#include "data_store.h"
#include "crypto.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QStringList>

static void err(ProjectError& e,const QString& c,const QString& m,bool r=false){e.code=c;e.message=m;e.retryable=r;}

QJsonObject DataStore::methodAuthLogin(const QJsonObject& p, ProjectError& e){
    const QString username=p.value("username").toString().trimmed();
    const QString password=p.value("password").toString();
    if(username.isEmpty()||password.isEmpty()){err(e,"BAD_REQUEST","username and password are required");return {};}
    sqlite3_stmt* s=nullptr;
    if(!prepare(db_,"SELECT id,password_hash,status,is_root,authz_version FROM app_user WHERE username=?",&s,nullptr)){err(e,"INTERNAL","login query failed");return {};}
    sqlite3_bind_text(s,1,username.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);audit({},"AUTH_LOGIN","USER",username,"DENIED");err(e,"UNAUTHORIZED","invalid credentials");return {};}
    const QString id=text(s,0), hash=text(s,1), status=text(s,2); sqlite3_finalize(s);
    if(status!="ACTIVE"||!fgPasswordVerify(password,hash)){audit(id,"AUTH_LOGIN","USER",id,"DENIED");err(e,"UNAUTHORIZED","invalid credentials");return {};}
    QByteArray rawToken,rawCsrf; if(!fgRandomBytes(rawToken,32)||!fgRandomBytes(rawCsrf,24)){err(e,"INTERNAL","random generation failed");return {};}
    const QString token=QString::fromLatin1(rawToken.toBase64(QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals));
    const QString csrf=QString::fromLatin1(rawCsrf.toBase64(QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals));
    const QString created=now(); const QString expires=QDateTime::currentDateTimeUtc().addSecs(12*3600).toString(Qt::ISODateWithMs);
    if(!prepare(db_,"INSERT INTO auth_session(token_hash,user_id,csrf_token,created_at,expires_at) VALUES(?,?,?,?,?)",&s,nullptr)){err(e,"INTERNAL","session insert failed");return {};}
    const QString tokenHash=hashToken(token);
    sqlite3_bind_text(s,1,tokenHash.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_text(s,3,csrf.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,created.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_text(s,5,expires.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);err(e,"INTERNAL","session insert failed");return {};}sqlite3_finalize(s);
    QJsonObject ctx=userContext(id,e);if(e.isError())return {};
    ctx["sessionToken"]=token;ctx["csrfToken"]=csrf;ctx["expiresAt"]=expires;
    audit(id,"AUTH_LOGIN","USER",id,"SUCCESS"); return ctx;
}

QJsonObject DataStore::methodAuthValidate(const QJsonObject& p, ProjectError& e){
    const QString token=p.value("token").toString(); if(token.isEmpty()){err(e,"UNAUTHORIZED","missing session");return {};}
    sqlite3_stmt* s=nullptr;
    if(!prepare(db_,"SELECT user_id,expires_at FROM auth_session WHERE token_hash=?",&s,nullptr)){err(e,"INTERNAL","session query failed");return {};}
    sqlite3_bind_text(s,1,hashToken(token).toUtf8().constData(),-1,SQLITE_TRANSIENT);
    if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);err(e,"UNAUTHORIZED","invalid session");return {};}
    const QString uid=text(s,0); const QDateTime exp=QDateTime::fromString(text(s,1),Qt::ISODateWithMs);sqlite3_finalize(s);
    if(!exp.isValid()||exp<=QDateTime::currentDateTimeUtc()){err(e,"UNAUTHORIZED","session expired");return {};}
    return userContext(uid,e);
}

QJsonObject DataStore::methodAuthLogout(const QJsonObject& p, ProjectError& e){
    const QString token=p.value("token").toString(); if(token.isEmpty()){err(e,"UNAUTHORIZED","missing session");return {};}
    sqlite3_stmt* s=nullptr;if(!prepare(db_,"DELETE FROM auth_session WHERE token_hash=?",&s,nullptr)){err(e,"INTERNAL","logout failed");return {};}
    sqlite3_bind_text(s,1,hashToken(token).toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
    return QJsonObject{{"loggedOut",true}};
}

QJsonObject DataStore::methodAuthz(const QString& method,const QJsonObject& p,ProjectError& e){
    if(method=="authz.catalog"){
        const QString requester=p.value("requesterUserId").toString();
        if(!isRoot(requester)){err(e,"FORBIDDEN","only root can read permission catalog");return {};}
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT permission_key,module,name,root_only,is_management FROM permission ORDER BY module,permission_key",&s,nullptr)){err(e,"INTERNAL","catalog query failed");return {};}
        QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW)out.append(QJsonObject{{"key",text(s,0)},{"module",text(s,1)},{"name",text(s,2)},{"rootOnly",integer(s,3)==1},{"management",integer(s,4)==1}});sqlite3_finalize(s);
        return QJsonObject{{"permissions",out}};
    }
    if(method=="authz.check"){
        const QString uid=p.value("userId").toString(); const QString perm=p.value("permission").toString(); const QString site=p.value("siteId").toString();
        ProjectError local; if(uid.isEmpty()||perm.isEmpty()||!authorize(uid,perm,site,local)){err(e,"FORBIDDEN","permission denied");return {};}
        return QJsonObject{{"allowed",true},{"authzVersion",userContext(uid,local).value("authzVersion")}};
    }
    err(e,"BAD_REQUEST","unknown authz method");return {};
}

QJsonObject DataStore::methodUsers(const QString& method,const QJsonObject& p,ProjectError& e){
    const QString requester=p.value("requesterUserId").toString();
    if(!isRoot(requester)){err(e,"FORBIDDEN","only root can manage users");return {};}
    if(method=="user.list"){
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT id,username,display_name,status,is_root,authz_version FROM app_user ORDER BY is_root DESC,username",&s,nullptr)){err(e,"INTERNAL","user query failed");return {};}
        QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW){
            const QString uid=text(s,0);QJsonArray perms,sites;
            sqlite3_stmt* ps=nullptr;
            if(prepare(db_,"SELECT p.permission_key FROM permission p JOIN user_permission up ON up.permission_id=p.id WHERE up.user_id=? ORDER BY p.permission_key",&ps,nullptr)){
                sqlite3_bind_text(ps,1,uid.toUtf8().constData(),-1,SQLITE_TRANSIENT);while(sqlite3_step(ps)==SQLITE_ROW)perms.append(text(ps,0));sqlite3_finalize(ps);
            }
            if(prepare(db_,"SELECT site_id FROM user_site_scope WHERE user_id=? ORDER BY site_id",&ps,nullptr)){
                sqlite3_bind_text(ps,1,uid.toUtf8().constData(),-1,SQLITE_TRANSIENT);while(sqlite3_step(ps)==SQLITE_ROW)sites.append(text(ps,0));sqlite3_finalize(ps);
            }
            out.append(QJsonObject{{"id",uid},{"username",text(s,1)},{"displayName",text(s,2)},{"status",text(s,3)},{"isRoot",integer(s,4)==1},{"authzVersion",integer(s,5)},{"permissions",perms},{"siteIds",sites}});
        }sqlite3_finalize(s);return QJsonObject{{"users",out}};
    }
    if(method=="user.permission.set"){
        const QString target=p.value("userId").toString(); const QJsonArray keys=p.value("permissionKeys").toArray();
        if(target.isEmpty()){err(e,"BAD_REQUEST","userId is required");return {};}
        if(isRoot(target)){err(e,"CONFLICT","root permissions are implicit and cannot be changed");return {};}
        if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){err(e,"INTERNAL","transaction failed");return {};}
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"DELETE FROM user_permission WHERE user_id=?",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","permission update failed");return {};}
        sqlite3_bind_text(s,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
        for(const auto& v:keys){
            const QString key=v.toString(); if(key.isEmpty())continue;
            if(sqlite3_prepare_v2(db_,"INSERT INTO user_permission(user_id,permission_id,granted_by,granted_at) SELECT ?,p.id,?,? FROM permission p WHERE p.permission_key=? AND p.root_only=0",-1,&s,nullptr)!=SQLITE_OK){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","permission update failed");return {};}
            sqlite3_bind_text(s,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            sqlite3_bind_text(s,3,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,key.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            sqlite3_step(s);sqlite3_finalize(s);
        }
        if(sqlite3_prepare_v2(db_,"UPDATE app_user SET authz_version=authz_version+1,updated_at=? WHERE id=?",-1,&s,nullptr)!=SQLITE_OK){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","authz version update failed");return {};}
        sqlite3_bind_text(s,1,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
        if(!exec(db_,"COMMIT;",nullptr)){err(e,"INTERNAL","commit failed");return {};}
        audit(requester,"USER_PERMISSION_SET","USER",target,"SUCCESS",QString::fromUtf8(QJsonDocument(keys).toJson(QJsonDocument::Compact)));
        return QJsonObject{{"updated",true},{"userId",target}};
    }
    if(method=="user.scope.set"){
        const QString target=p.value("userId").toString(); const QJsonArray sites=p.value("siteIds").toArray();
        if(target.isEmpty()||isRoot(target)){err(e,"BAD_REQUEST","non-root userId is required");return {};}
        exec(db_,"BEGIN IMMEDIATE;",nullptr);sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"DELETE FROM user_site_scope WHERE user_id=?",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","scope update failed");return {};}
        sqlite3_bind_text(s,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
        for(const auto& v:sites){if(!prepare(db_,"INSERT OR IGNORE INTO user_site_scope(user_id,site_id,granted_by,granted_at) VALUES(?,?,?,?)",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","scope update failed");return {};}
            sqlite3_bind_text(s,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,v.toString().toUtf8().constData(),-1,SQLITE_TRANSIENT);
            sqlite3_bind_text(s,3,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);}
        if(!prepare(db_,"UPDATE app_user SET authz_version=authz_version+1,updated_at=? WHERE id=?",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","scope update failed");return {};}
        sqlite3_bind_text(s,1,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
        if(!exec(db_,"COMMIT;",nullptr)){err(e,"INTERNAL","commit failed");return {};}
        audit(requester,"USER_SCOPE_SET","USER",target,"SUCCESS",QString::fromUtf8(QJsonDocument(sites).toJson(QJsonDocument::Compact)));
        return QJsonObject{{"updated",true},{"userId",target}};
    }
    err(e,"BAD_REQUEST","unknown user method");return {};
}

QJsonObject DataStore::methodTopology(const QString& method,const QJsonObject& p,ProjectError& e){
    const QString requester=p.value("requesterUserId").toString(); if(requester.isEmpty()){err(e,"UNAUTHORIZED","requester is required");return {};}
    if(method=="topology.sites"){
        sqlite3_stmt* s=nullptr;QString q=isRoot(requester)?"SELECT id,name,status FROM site WHERE status='ACTIVE' ORDER BY name":
            "SELECT s.id,s.name,s.status FROM site s JOIN user_site_scope us ON us.site_id=s.id WHERE us.user_id=? ORDER BY s.name";
        if(!prepare(db_,q,&s,nullptr)){err(e,"INTERNAL","site query failed");return {};}if(!isRoot(requester))sqlite3_bind_text(s,1,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW)out.append(QJsonObject{{"id",text(s,0)},{"name",text(s,1)},{"status",text(s,2)}});sqlite3_finalize(s);
        return QJsonObject{{"sites",out}};
    }
    const QString channelId=p.value("channelId").toString();
    QString q="SELECT c.id,c.name,c.channel_code,c.status,s.id,s.name,d.name FROM channel c JOIN device d ON d.id=c.device_id JOIN area a ON a.id=d.area_id JOIN site s ON s.id=a.site_id";
    if(!isRoot(requester)) q+=" JOIN user_site_scope us ON us.site_id=s.id AND us.user_id=? ";
    if(!channelId.isEmpty()) q+=" WHERE c.id=? ";
    q+=" ORDER BY c.channel_code";
    sqlite3_stmt* s=nullptr;if(!prepare(db_,q,&s,nullptr)){err(e,"INTERNAL","channel query failed");return {};}
    int idx=1;if(!isRoot(requester))sqlite3_bind_text(s,idx++,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    if(!channelId.isEmpty())sqlite3_bind_text(s,idx++,channelId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW)out.append(QJsonObject{{"id",text(s,0)},{"name",text(s,1)},{"code",text(s,2)},{"status",text(s,3)},{"siteId",text(s,4)},{"siteName",text(s,5)},{"deviceName",text(s,6)}});sqlite3_finalize(s);
    if(method=="topology.channel.get"){if(out.isEmpty()){err(e,"NOT_FOUND","channel not found");return {};}return out.first().toObject();}
    if(method=="topology.channels")return QJsonObject{{"channels",out}};
    err(e,"BAD_REQUEST","unknown topology method");return {};
}

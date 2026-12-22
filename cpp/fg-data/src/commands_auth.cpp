#include "data_store.h"
#include "crypto.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>

static void err(ProjectError& e,const QString& c,const QString& m,bool r=false){e.code=c;e.message=m;e.retryable=r;}

QJsonObject DataStore::methodAuthBootstrapStatus(ProjectError& e){
    sqlite3_stmt* s=nullptr;
    if(!prepare(db_,"SELECT COUNT(*) FROM app_user WHERE is_root=1",&s,nullptr)){err(e,"INTERNAL","bootstrap status query failed");return {};}
    const bool initialized=sqlite3_step(s)==SQLITE_ROW&&sqlite3_column_int(s,0)==1;sqlite3_finalize(s);
    return QJsonObject{{"initialized",initialized},{"keyRequired",!qEnvironmentVariable("FG_BOOTSTRAP_KEY_HASH").isEmpty()}};
}

QJsonObject DataStore::methodAuthBootstrapRoot(const QJsonObject& p,ProjectError& e){
    const QString username=p.value("username").toString().trimmed();
    const QString displayName=p.value("displayName").toString().trimmed();
    const QString password=p.value("password").toString();
    const QString bootstrapKey=p.value("bootstrapKey").toString().trimmed().toLower();
    const QString expectedHash=qEnvironmentVariable("FG_BOOTSTRAP_KEY_HASH").trimmed().toLower();
    if(expectedHash.size()!=64){err(e,"FORBIDDEN","bootstrap key is not configured");return {};}
    if(!QRegularExpression("^[0-9a-f]{32}$").match(bootstrapKey).hasMatch()){err(e,"BAD_REQUEST","bootstrap key must be 32 hexadecimal characters");return {};}
    const QByteArray actualHash=fgSha256Hex(bootstrapKey.toUtf8()).toLatin1().toLower();
    unsigned char hashDiff=0;
    for(int i=0;i<actualHash.size();++i)hashDiff|=static_cast<unsigned char>(actualHash[i]^expectedHash.toLatin1()[i]);
    if(hashDiff!=0){err(e,"FORBIDDEN","invalid bootstrap key");return {};}
    const QRegularExpression usernamePattern("^[A-Za-z0-9._-]{3,32}$");
    if(!usernamePattern.match(username).hasMatch()){err(e,"BAD_REQUEST","username must be 3-32 characters using letters, numbers, dot, underscore or hyphen");return {};}
    if(displayName.isEmpty()||displayName.size()>64){err(e,"BAD_REQUEST","displayName is required and must be at most 64 characters");return {};}
    if(password.size()<12||password.size()>128){err(e,"BAD_REQUEST","password must be 12-128 characters");return {};}
    if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){err(e,"INTERNAL","bootstrap transaction failed");return {};}
    sqlite3_stmt* s=nullptr;
    if(!prepare(db_,"SELECT COUNT(*) FROM app_user WHERE is_root=1",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);return {};}
    const bool exists=sqlite3_step(s)==SQLITE_ROW&&sqlite3_column_int(s,0)>0;sqlite3_finalize(s);
    if(exists){exec(db_,"ROLLBACK;",nullptr);err(e,"CONFLICT","root account is already initialized");return {};}
    const QString hash=fgPasswordHash(password);if(hash.isEmpty()){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","password hash failed");return {};}
    const QString ts=now();
    if(!prepare(db_,"INSERT INTO app_user(id,username,display_name,password_hash,status,is_root,authz_version,must_change_password,created_at,updated_at) VALUES('user-root',?,?,?,'ACTIVE',1,1,0,?,?)",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);return {};}
    sqlite3_bind_text(s,1,username.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,displayName.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_text(s,3,hash.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);exec(db_,"ROLLBACK;",nullptr);err(e,"CONFLICT","root account could not be created");return {};}sqlite3_finalize(s);
    if(!exec(db_,"COMMIT;",nullptr)){err(e,"INTERNAL","bootstrap commit failed");return {};}
    audit("user-root","ROOT_BOOTSTRAP","USER","user-root","SUCCESS",username);
    return QJsonObject{{"initialized",true},{"user",QJsonObject{{"id","user-root"},{"username",username},{"displayName",displayName},{"isRoot",true}}}};
}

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
    if(!prepare(db_,"SELECT user_id,csrf_token,expires_at FROM auth_session WHERE token_hash=?",&s,nullptr)){err(e,"INTERNAL","session query failed");return {};}
    sqlite3_bind_text(s,1,hashToken(token).toUtf8().constData(),-1,SQLITE_TRANSIENT);
    if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);err(e,"UNAUTHORIZED","invalid session");return {};}
    const QString uid=text(s,0),storedCsrf=text(s,1);
    const QDateTime exp=QDateTime::fromString(text(s,2),Qt::ISODateWithMs);sqlite3_finalize(s);
    if(!exp.isValid()||exp<=QDateTime::currentDateTimeUtc()){err(e,"UNAUTHORIZED","session expired");return {};}
    if(p.contains("csrfToken")){
        const QJsonValue supplied=p.value("csrfToken");
        const QByteArray actual=supplied.isString()?supplied.toString().toUtf8():QByteArray();
        const QByteArray expected=storedCsrf.toUtf8();
        unsigned char diff=static_cast<unsigned char>(actual.size()!=expected.size());
        const qsizetype length=std::max(actual.size(),expected.size());
        for(qsizetype i=0;i<length;++i){
            const unsigned char a=i<actual.size()?static_cast<unsigned char>(actual.at(i)):0;
            const unsigned char b=i<expected.size()?static_cast<unsigned char>(expected.at(i)):0;
            diff|=static_cast<unsigned char>(a^b);
        }
        if(diff!=0){err(e,"FORBIDDEN","CSRF validation failed");return {};}
    }
    return userContext(uid,e);
}

QJsonObject DataStore::methodAuthLogout(const QJsonObject& p, ProjectError& e){
    const QString token=p.value("token").toString(); if(token.isEmpty()){err(e,"UNAUTHORIZED","missing session");return {};}
    sqlite3_stmt* s=nullptr;if(!prepare(db_,"DELETE FROM auth_session WHERE token_hash=?",&s,nullptr)){err(e,"INTERNAL","logout failed");return {};}
    sqlite3_bind_text(s,1,hashToken(token).toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
    return QJsonObject{{"loggedOut",true}};
}

QJsonObject DataStore::methodAuthz(const QString& method,const QJsonObject& p,ProjectError& e){
    if(method=="auth.context"){
        const QString requester=p.value("requesterUserId").toString();
        const QString target=p.value("userId").toString(requester);
        if(requester.isEmpty()||target.isEmpty()||!isRoot(requester)&&requester!=target){
            err(e,"FORBIDDEN","permission denied");return {};
        }
        return userContext(target,e);
    }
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
    if(method=="auth.change_password"){
        const QString requester=p.value("requesterUserId").toString();
        const QString current=p.value("currentPassword").toString();
        const QString next=p.value("newPassword").toString();
        if(requester.isEmpty()||current.isEmpty()||next.size()<12||next.size()>128){
            err(e,"BAD_REQUEST","currentPassword and a 12-128 character newPassword are required");return {};
        }
        if(current==next){err(e,"BAD_REQUEST","newPassword must differ from currentPassword");return {};}
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"SELECT password_hash,status FROM app_user WHERE id=?",&s,nullptr)){
            err(e,"INTERNAL","user lookup failed");return {};
        }
        sqlite3_bind_text(s,1,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_ROW){sqlite3_finalize(s);err(e,"UNAUTHORIZED","invalid user");return {};}
        const QString hash=text(s,0),status=text(s,1);sqlite3_finalize(s);
        if(status!="ACTIVE"||!fgPasswordVerify(current,hash)){
            err(e,"UNAUTHORIZED","current password is invalid");return {};
        }
        const QString newHash=fgPasswordHash(next);
        if(newHash.isEmpty()){err(e,"INTERNAL","password hash failed");return {};}
        if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){err(e,"INTERNAL","transaction failed");return {};}
        if(!prepare(db_,"UPDATE app_user SET password_hash=?,must_change_password=0,authz_version=authz_version+1,updated_at=? WHERE id=?",&s,nullptr)){
            exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","password change failed");return {};
        }
        sqlite3_bind_text(s,1,newHash.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,2,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,3,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        const bool updated=sqlite3_step(s)==SQLITE_DONE&&sqlite3_changes(db_)==1;sqlite3_finalize(s);
        if(!updated){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","password change failed");return {};}
        int revoked=0;
        if(prepare(db_,"DELETE FROM auth_session WHERE user_id=?",&s,nullptr)){
            sqlite3_bind_text(s,1,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            sqlite3_step(s);revoked=sqlite3_changes(db_);sqlite3_finalize(s);
        }
        if(!exec(db_,"COMMIT;",nullptr)){err(e,"INTERNAL","commit failed");return {};}
        audit(requester,"AUTH_PASSWORD_CHANGE","USER",requester,"SUCCESS");
        return QJsonObject{{"updated",true},{"reauthRequired",true},{"sessionsRevoked",revoked}};
    }
    err(e,"BAD_REQUEST","unknown authz method");return {};
}

QJsonObject DataStore::methodUsers(const QString& method,const QJsonObject& p,ProjectError& e){
    const QString requester=p.value("requesterUserId").toString();
    if(!isRoot(requester)){err(e,"FORBIDDEN","only root can manage users");return {};}
    if(method=="user.list"){
        sqlite3_stmt* s=nullptr;if(!prepare(db_,"SELECT id,username,display_name,status,is_root,authz_version,must_change_password,created_at,updated_at FROM app_user ORDER BY is_root DESC,username",&s,nullptr)){err(e,"INTERNAL","user query failed");return {};}
        QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW){
            const QString uid=text(s,0);QJsonArray perms,sites;
            sqlite3_stmt* ps=nullptr;
            if(prepare(db_,"SELECT p.permission_key FROM permission p JOIN user_permission up ON up.permission_id=p.id WHERE up.user_id=? ORDER BY p.permission_key",&ps,nullptr)){
                sqlite3_bind_text(ps,1,uid.toUtf8().constData(),-1,SQLITE_TRANSIENT);while(sqlite3_step(ps)==SQLITE_ROW)perms.append(text(ps,0));sqlite3_finalize(ps);
            }
            if(prepare(db_,"SELECT site_id FROM user_site_scope WHERE user_id=? ORDER BY site_id",&ps,nullptr)){
                sqlite3_bind_text(ps,1,uid.toUtf8().constData(),-1,SQLITE_TRANSIENT);while(sqlite3_step(ps)==SQLITE_ROW)sites.append(text(ps,0));sqlite3_finalize(ps);
            }
            out.append(QJsonObject{{"id",uid},{"username",text(s,1)},{"displayName",text(s,2)},{"status",text(s,3)},{"isRoot",integer(s,4)==1},{"authzVersion",integer(s,5)},{"mustChangePassword",integer(s,6)==1},{"createdAt",text(s,7)},{"updatedAt",text(s,8)},{"permissions",perms},{"siteIds",sites}});
        }sqlite3_finalize(s);return QJsonObject{{"users",out}};
    }
    if(method=="user.create"){
        const QString username=p.value("username").toString().trimmed();
        const QString displayName=p.value("displayName").toString().trimmed();
        const QString password=p.value("password").toString();
        static const QRegularExpression usernamePattern("^[A-Za-z0-9._-]{3,32}$");
        if(!usernamePattern.match(username).hasMatch()){
            err(e,"BAD_REQUEST","username must be 3-32 characters using letters, numbers, dot, underscore or hyphen");return {};
        }
        if(displayName.isEmpty()||displayName.size()>64){
            err(e,"BAD_REQUEST","displayName is required and must be at most 64 characters");return {};
        }
        if(password.size()<12||password.size()>128){
            err(e,"BAD_REQUEST","password must be 12-128 characters");return {};
        }
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"SELECT 1 FROM app_user WHERE username=?",&s,nullptr)){
            err(e,"INTERNAL","user lookup failed");return {};
        }
        sqlite3_bind_text(s,1,username.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        const bool duplicate=sqlite3_step(s)==SQLITE_ROW;sqlite3_finalize(s);
        if(duplicate){err(e,"CONFLICT","username already exists");return {};}
        const QString hash=fgPasswordHash(password);
        if(hash.isEmpty()){err(e,"INTERNAL","password hash failed");return {};}
        const QString id=newId(),ts=now();
        if(!prepare(db_,"INSERT INTO app_user(id,username,display_name,password_hash,status,is_root,authz_version,must_change_password,created_at,updated_at) VALUES(?,?,?,?,'ACTIVE',0,1,1,?,?)",&s,nullptr)){
            err(e,"INTERNAL","user create failed");return {};
        }
        sqlite3_bind_text(s,1,id.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,2,username.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,3,displayName.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,4,hash.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,5,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,6,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        const int rc=sqlite3_step(s);sqlite3_finalize(s);
        if(rc!=SQLITE_DONE){
            if(rc==SQLITE_CONSTRAINT){err(e,"CONFLICT","username already exists");}
            else {err(e,"INTERNAL","user create failed");}
            return {};
        }
        audit(requester,"USER_CREATE","USER",id,"SUCCESS",username);
        return QJsonObject{{"user",QJsonObject{{"id",id},{"username",username},{"displayName",displayName},
            {"status","ACTIVE"},{"isRoot",false},{"authzVersion",1},{"mustChangePassword",true},
            {"createdAt",ts},{"updatedAt",ts},{"permissions",QJsonArray{}},{"siteIds",QJsonArray{}}}}};
    }
    if(method=="user.permission.set"){
        const QString target=p.value("userId").toString();
        if(!p.value("permissionKeys").isArray()){err(e,"BAD_REQUEST","permissionKeys must be an array");return {};}
        const QJsonArray keys=p.value("permissionKeys").toArray();
        if(target.isEmpty()){err(e,"BAD_REQUEST","userId is required");return {};}
        sqlite3_stmt* lookup=nullptr;
        if(!prepare(db_,"SELECT is_root FROM app_user WHERE id=?", &lookup,nullptr)){err(e,"INTERNAL","user lookup failed");return {};}
        sqlite3_bind_text(lookup,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(lookup)!=SQLITE_ROW){sqlite3_finalize(lookup);err(e,"NOT_FOUND","user not found");return {};}
        const bool targetIsRoot=sqlite3_column_int(lookup,0)==1;sqlite3_finalize(lookup);
        if(targetIsRoot){err(e,"CONFLICT","root permissions are implicit and cannot be changed");return {};}
        QSet<QString> normalizedKeys;
        for(const auto& value:keys){
            if(!value.isString()){err(e,"BAD_REQUEST","permissionKeys must contain strings");return {};}
            const QString key=value.toString();
            if(key.isEmpty()){err(e,"BAD_REQUEST","permissionKeys cannot contain empty values");return {};}
            sqlite3_stmt* permission=nullptr;
            if(!prepare(db_,"SELECT root_only FROM permission WHERE permission_key=?",&permission,nullptr)){
                err(e,"INTERNAL","permission lookup failed");return {};
            }
            sqlite3_bind_text(permission,1,key.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            if(sqlite3_step(permission)!=SQLITE_ROW){
                sqlite3_finalize(permission);err(e,"BAD_REQUEST","unknown permission key: "+key);return {};
            }
            const bool rootOnly=sqlite3_column_int(permission,0)==1;sqlite3_finalize(permission);
            if(rootOnly){err(e,"BAD_REQUEST","root-only permission cannot be granted: "+key);return {};}
            normalizedKeys.insert(key);
        }
        if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){err(e,"INTERNAL","transaction failed");return {};}
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"DELETE FROM user_permission WHERE user_id=?",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","permission update failed");return {};}
        sqlite3_bind_text(s,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
        for(const QString& key:normalizedKeys){
            if(!prepare(db_,"INSERT INTO user_permission(user_id,permission_id,granted_by,granted_at) SELECT ?,id,?,? FROM permission WHERE permission_key=? AND root_only=0",&s,nullptr)){
                exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","permission update failed");return {};
            }
            sqlite3_bind_text(s,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            sqlite3_bind_text(s,2,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            sqlite3_bind_text(s,3,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);
            sqlite3_bind_text(s,4,key.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            const int rc=sqlite3_step(s);sqlite3_finalize(s);
            if(rc!=SQLITE_DONE||sqlite3_changes(db_)!=1){
                exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","permission update failed");return {};
            }
        }
        if(sqlite3_prepare_v2(db_,"UPDATE app_user SET authz_version=authz_version+1,updated_at=? WHERE id=?",-1,&s,nullptr)!=SQLITE_OK){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","authz version update failed");return {};}
        sqlite3_bind_text(s,1,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
        if(!exec(db_,"COMMIT;",nullptr)){err(e,"INTERNAL","commit failed");return {};}
        audit(requester,"USER_PERMISSION_SET","USER",target,"SUCCESS",QString::fromUtf8(QJsonDocument(keys).toJson(QJsonDocument::Compact)));
        return QJsonObject{{"updated",true},{"userId",target}};
    }
    if(method=="user.scope.set"){
        const QString target=p.value("userId").toString();
        if(!p.value("siteIds").isArray()){err(e,"BAD_REQUEST","siteIds must be an array");return {};}
        const QJsonArray sites=p.value("siteIds").toArray();
        if(target.isEmpty()){err(e,"BAD_REQUEST","userId is required");return {};}
        sqlite3_stmt* lookup=nullptr;
        if(!prepare(db_,"SELECT is_root FROM app_user WHERE id=?", &lookup,nullptr)){err(e,"INTERNAL","user lookup failed");return {};}
        sqlite3_bind_text(lookup,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(lookup)!=SQLITE_ROW){sqlite3_finalize(lookup);err(e,"NOT_FOUND","user not found");return {};}
        const bool targetIsRoot=sqlite3_column_int(lookup,0)==1;sqlite3_finalize(lookup);
        if(targetIsRoot){err(e,"CONFLICT","root scope is implicit and cannot be changed");return {};}
        QSet<QString> normalizedSites;
        for(const auto& value:sites){
            if(!value.isString()){err(e,"BAD_REQUEST","siteIds must contain strings");return {};}
            const QString siteId=value.toString();
            if(siteId.isEmpty()){err(e,"BAD_REQUEST","siteIds cannot contain empty values");return {};}
            sqlite3_stmt* site=nullptr;
            if(!prepare(db_,"SELECT 1 FROM site WHERE id=? AND status='ACTIVE'",&site,nullptr)){
                err(e,"INTERNAL","site lookup failed");return {};
            }
            sqlite3_bind_text(site,1,siteId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            const bool found=sqlite3_step(site)==SQLITE_ROW;sqlite3_finalize(site);
            if(!found){err(e,"BAD_REQUEST","unknown or inactive siteId: "+siteId);return {};}
            normalizedSites.insert(siteId);
        }
        if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){err(e,"INTERNAL","transaction failed");return {};}
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"DELETE FROM user_site_scope WHERE user_id=?",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","scope update failed");return {};}
        sqlite3_bind_text(s,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
        for(const QString& siteId:normalizedSites){
            if(!prepare(db_,"INSERT INTO user_site_scope(user_id,site_id,granted_by,granted_at) VALUES(?,?,?,?)",&s,nullptr)){
                exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","scope update failed");return {};
            }
            sqlite3_bind_text(s,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,siteId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            sqlite3_bind_text(s,3,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);
            const int rc=sqlite3_step(s);sqlite3_finalize(s);
            if(rc!=SQLITE_DONE){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","scope update failed");return {};}
        }
        if(!prepare(db_,"UPDATE app_user SET authz_version=authz_version+1,updated_at=? WHERE id=?",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","scope update failed");return {};}
        sqlite3_bind_text(s,1,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
        if(!exec(db_,"COMMIT;",nullptr)){err(e,"INTERNAL","commit failed");return {};}
        audit(requester,"USER_SCOPE_SET","USER",target,"SUCCESS",QString::fromUtf8(QJsonDocument(sites).toJson(QJsonDocument::Compact)));
        return QJsonObject{{"updated",true},{"userId",target}};
    }
    if(method=="user.update"){
        const QString target=p.value("userId").toString();
        const QString displayName=p.value("displayName").toString().trimmed();
        if(target.isEmpty()||displayName.isEmpty()||displayName.size()>64){
            err(e,"BAD_REQUEST","userId and displayName (1-64 characters) are required");return {};
        }
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"UPDATE app_user SET display_name=?,updated_at=? WHERE id=?",&s,nullptr)){
            err(e,"INTERNAL","user update failed");return {};
        }
        sqlite3_bind_text(s,1,displayName.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,2,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,3,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        const bool ok=sqlite3_step(s)==SQLITE_DONE&&sqlite3_changes(db_)==1;sqlite3_finalize(s);
        if(!ok){err(e,"NOT_FOUND","user not found");return {};}
        audit(requester,"USER_UPDATE","USER",target,"SUCCESS",displayName);
        return QJsonObject{{"updated",true},{"userId",target},{"displayName",displayName}};
    }
    if(method=="user.status.set"){
        const QString target=p.value("userId").toString();
        const QString status=p.value("status").toString();
        if(target.isEmpty()||(status!="ACTIVE"&&status!="DISABLED")){
            err(e,"BAD_REQUEST","userId and status (ACTIVE or DISABLED) are required");return {};
        }
        sqlite3_stmt* lookup=nullptr;
        if(!prepare(db_,"SELECT is_root FROM app_user WHERE id=?",&lookup,nullptr)){
            err(e,"INTERNAL","user lookup failed");return {};
        }
        sqlite3_bind_text(lookup,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(lookup)!=SQLITE_ROW){sqlite3_finalize(lookup);err(e,"NOT_FOUND","user not found");return {};}
        const bool targetIsRoot=sqlite3_column_int(lookup,0)==1;sqlite3_finalize(lookup);
        if(targetIsRoot){err(e,"CONFLICT","root account cannot be disabled or re-enabled through user status");return {};}
        if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){err(e,"INTERNAL","transaction failed");return {};}
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"UPDATE app_user SET status=?,authz_version=authz_version+1,updated_at=? WHERE id=?",&s,nullptr)){
            exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","user status update failed");return {};
        }
        sqlite3_bind_text(s,1,status.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,2,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,3,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        const bool updated=sqlite3_step(s)==SQLITE_DONE&&sqlite3_changes(db_)==1;sqlite3_finalize(s);
        if(!updated){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","user status update failed");return {};}
        int revoked=0;
        if(status=="DISABLED"){
            if(prepare(db_,"DELETE FROM auth_session WHERE user_id=?",&s,nullptr)){
                sqlite3_bind_text(s,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);
                sqlite3_step(s);revoked=sqlite3_changes(db_);sqlite3_finalize(s);
            }
        }
        if(!exec(db_,"COMMIT;",nullptr)){err(e,"INTERNAL","commit failed");return {};}
        audit(requester,"USER_STATUS_SET","USER",target,"SUCCESS",status);
        return QJsonObject{{"updated",true},{"userId",target},{"status",status},{"sessionsRevoked",revoked}};
    }
    if(method=="user.password.reset"){
        const QString target=p.value("userId").toString();
        const QString password=p.value("password").toString();
        const bool requireChange=p.value("requireChange").toBool(true);
        if(target.isEmpty()||password.size()<12||password.size()>128){
            err(e,"BAD_REQUEST","userId and a 12-128 character password are required");return {};
        }
        sqlite3_stmt* lookup=nullptr;
        if(!prepare(db_,"SELECT is_root FROM app_user WHERE id=?",&lookup,nullptr)){
            err(e,"INTERNAL","user lookup failed");return {};
        }
        sqlite3_bind_text(lookup,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(lookup)!=SQLITE_ROW){sqlite3_finalize(lookup);err(e,"NOT_FOUND","user not found");return {};}
        const bool targetIsRoot=sqlite3_column_int(lookup,0)==1;sqlite3_finalize(lookup);
        if(targetIsRoot){
            err(e,"CONFLICT","root password must be changed by root through self-service");return {};
        }
        const QString hash=fgPasswordHash(password);
        if(hash.isEmpty()){err(e,"INTERNAL","password hash failed");return {};}
        if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){err(e,"INTERNAL","transaction failed");return {};}
        sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"UPDATE app_user SET password_hash=?,must_change_password=?,authz_version=authz_version+1,updated_at=? WHERE id=?",&s,nullptr)){
            exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","password reset failed");return {};
        }
        sqlite3_bind_text(s,1,hash.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_int(s,2,requireChange?1:0);
        sqlite3_bind_text(s,3,now().toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(s,4,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        const bool updated=sqlite3_step(s)==SQLITE_DONE&&sqlite3_changes(db_)==1;sqlite3_finalize(s);
        if(!updated){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","password reset failed");return {};}
        int revoked=0;
        if(prepare(db_,"DELETE FROM auth_session WHERE user_id=?",&s,nullptr)){
            sqlite3_bind_text(s,1,target.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            sqlite3_step(s);revoked=sqlite3_changes(db_);sqlite3_finalize(s);
        }
        if(!exec(db_,"COMMIT;",nullptr)){err(e,"INTERNAL","commit failed");return {};}
        audit(requester,"USER_PASSWORD_RESET","USER",target,"SUCCESS",requireChange?"must-change":"reset");
        return QJsonObject{{"updated",true},{"userId",target},{"mustChangePassword",requireChange},{"sessionsRevoked",revoked}};
    }
    err(e,"BAD_REQUEST","unknown user method");return {};
}

QJsonObject DataStore::methodTopology(const QString& method,const QJsonObject& p,ProjectError& e){
    const QString requester=p.value("requesterUserId").toString();
    if(requester.isEmpty()){err(e,"UNAUTHORIZED","requester is required");return {};}
    if(method=="topology.sites"){
        sqlite3_stmt* s=nullptr;QString q=isRoot(requester)?"SELECT id,name,status FROM site WHERE status='ACTIVE' ORDER BY name":
            "SELECT s.id,s.name,s.status FROM site s JOIN user_site_scope us ON us.site_id=s.id WHERE us.user_id=? ORDER BY s.name";
        if(!prepare(db_,q,&s,nullptr)){err(e,"INTERNAL","site query failed");return {};}if(!isRoot(requester))sqlite3_bind_text(s,1,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW)out.append(QJsonObject{{"id",text(s,0)},{"name",text(s,1)},{"status",text(s,2)}});sqlite3_finalize(s);
        return QJsonObject{{"sites",out}};
    }
    if(method=="topology.devices"){
        if(!authorize(requester,"device.view","",e))return {};
        QString q="SELECT d.id,d.name,d.protocol,d.health_status,d.external_id,d.manufacturer,d.model,d.address,d.port,"
                  "a.id,a.name,s.id,s.name,d.created_at,d.updated_at FROM device d "
                  "JOIN area a ON a.id=d.area_id JOIN site s ON s.id=a.site_id";
        if(!isRoot(requester))q+=" JOIN user_site_scope us ON us.site_id=s.id AND us.user_id=? ";
        q+=" ORDER BY s.name,a.name,d.name";
        sqlite3_stmt* s=nullptr;if(!prepare(db_,q,&s,nullptr)){err(e,"INTERNAL","device query failed");return {};}
        if(!isRoot(requester))sqlite3_bind_text(s,1,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        QJsonArray devices;while(sqlite3_step(s)==SQLITE_ROW){
            const QString deviceId=text(s,0);QJsonArray channels;int online=0;
            sqlite3_stmt* cs=nullptr;
            if(!prepare(db_,"SELECT c.id,c.channel_code,c.name,c.status,COALESCE((SELECT st.url_ref FROM stream st WHERE st.channel_id=c.id AND st.role='main' ORDER BY st.rowid LIMIT 1),'') FROM channel c WHERE c.device_id=? ORDER BY c.channel_code",&cs,nullptr)){sqlite3_finalize(s);err(e,"INTERNAL","channel query failed");return {};}
            sqlite3_bind_text(cs,1,deviceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            while(sqlite3_step(cs)==SQLITE_ROW){const QString status=text(cs,3);if(status=="ONLINE")++online;channels.append(QJsonObject{{"id",text(cs,0)},{"code",text(cs,1)},{"name",text(cs,2)},{"status",status},{"sourceRef",text(cs,4)}});}
            sqlite3_finalize(cs);
            devices.append(QJsonObject{{"id",deviceId},{"name",text(s,1)},{"protocol",text(s,2)},{"healthStatus",text(s,3)},
                {"externalId",text(s,4)},{"manufacturer",text(s,5)},{"model",text(s,6)},{"address",text(s,7)},{"port",integer(s,8)},
                {"areaId",text(s,9)},{"areaName",text(s,10)},{"siteId",text(s,11)},{"siteName",text(s,12)},
                {"createdAt",text(s,13)},{"updatedAt",text(s,14)},{"channels",channels},{"channelCount",channels.size()},{"onlineChannelCount",online}});
        }sqlite3_finalize(s);return QJsonObject{{"devices",devices}};
    }
    if(method=="topology.device.upsert"){
        const QString siteId=p.value("siteId").toString(),externalId=p.value("externalId").toString().trimmed();
        const QString name=p.value("name").toString().trimmed(),sourceRef=p.value("sourceRef").toString().trimmed();
        if(siteId.isEmpty()||externalId.isEmpty()||name.isEmpty()||sourceRef.isEmpty()){err(e,"BAD_REQUEST","siteId, externalId, name and sourceRef are required");return {};}
        if(externalId.size()>240||name.size()>120||sourceRef.size()>160){err(e,"BAD_REQUEST","device fields are too long");return {};}
        if(!authorize(requester,"device.manage",siteId,e)||!authorize(requester,"channel.manage",siteId,e))return {};
        const QString ts=now();QString areaId;sqlite3_stmt* s=nullptr;
        if(!prepare(db_,"SELECT id FROM area WHERE site_id=? AND status='ACTIVE' ORDER BY created_at,id LIMIT 1",&s,nullptr)){err(e,"INTERNAL","area query failed");return {};}
        sqlite3_bind_text(s,1,siteId.toUtf8().constData(),-1,SQLITE_TRANSIENT);if(sqlite3_step(s)==SQLITE_ROW)areaId=text(s,0);sqlite3_finalize(s);
        if(areaId.isEmpty()){
            areaId=newId();if(!prepare(db_,"INSERT INTO area(id,site_id,parent_id,name,status,created_at) VALUES(?,?,NULL,?,'ACTIVE',?)",&s,nullptr)){err(e,"INTERNAL","area create failed");return {};}
            sqlite3_bind_text(s,1,areaId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,siteId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            sqlite3_bind_text(s,3,"默认区域",-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);err(e,"INTERNAL","area create failed");return {};}sqlite3_finalize(s);
        }
        QString deviceId;if(!prepare(db_,"SELECT id FROM device WHERE external_id=?",&s,nullptr)){err(e,"INTERNAL","device lookup failed");return {};}
        sqlite3_bind_text(s,1,externalId.toUtf8().constData(),-1,SQLITE_TRANSIENT);if(sqlite3_step(s)==SQLITE_ROW)deviceId=text(s,0);sqlite3_finalize(s);
        if(!exec(db_,"BEGIN IMMEDIATE;",nullptr)){err(e,"INTERNAL","transaction failed");return {};}
        const bool created=deviceId.isEmpty();if(created)deviceId=newId();
        const QString protocol=p.value("protocol").toString("ONVIF"),health=p.value("healthStatus").toString("ONLINE");
        const QString manufacturer=p.value("manufacturer").toString(),model=p.value("model").toString(),address=p.value("address").toString();
        const int port=p.value("port").toInt(0);
        const QString sql=created?
            "INSERT INTO device(id,area_id,name,protocol,health_status,external_id,manufacturer,model,address,port,created_at,updated_at) VALUES(?,?,?,?,?,?,?,?,?,?,?,?)":
            "UPDATE device SET area_id=?,name=?,protocol=?,health_status=?,external_id=?,manufacturer=?,model=?,address=?,port=?,updated_at=? WHERE id=?";
        if(!prepare(db_,sql,&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","device write failed");return {};}
        int i=1;
        if(created){sqlite3_bind_text(s,i++,deviceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,areaId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,name.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,protocol.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,health.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,externalId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,manufacturer.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,model.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,address.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int(s,i++,port);sqlite3_bind_text(s,i++,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);}
        else{sqlite3_bind_text(s,i++,areaId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,name.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,protocol.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,health.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,externalId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,manufacturer.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,model.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,address.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_int(s,i++,port);sqlite3_bind_text(s,i++,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,deviceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);}
        if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);exec(db_,"ROLLBACK;",nullptr);err(e,"CONFLICT","device write failed");return {};}sqlite3_finalize(s);
        QString channelId;if(!prepare(db_,"SELECT id FROM channel WHERE device_id=? ORDER BY created_at,id LIMIT 1",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","channel lookup failed");return {};}
        sqlite3_bind_text(s,1,deviceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);if(sqlite3_step(s)==SQLITE_ROW)channelId=text(s,0);sqlite3_finalize(s);
        const bool channelCreated=channelId.isEmpty();if(channelCreated)channelId=newId();
        const QString channelName=p.value("channelName").toString(name),channelCode=p.value("channelCode").toString("main");
        if(!prepare(db_,channelCreated?"INSERT INTO channel(id,device_id,channel_code,name,status,created_at,updated_at) VALUES(?,?,?,?,?,?,?)":"UPDATE channel SET channel_code=?,name=?,status=?,updated_at=? WHERE id=?",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","channel write failed");return {};}
        i=1;if(channelCreated){sqlite3_bind_text(s,i++,channelId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,deviceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,channelCode.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,channelName.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,health.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);}
        else{sqlite3_bind_text(s,i++,channelCode.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,channelName.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,health.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,i++,channelId.toUtf8().constData(),-1,SQLITE_TRANSIENT);}
        if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);exec(db_,"ROLLBACK;",nullptr);err(e,"CONFLICT","channel write failed");return {};}sqlite3_finalize(s);
        if(!prepare(db_,"UPDATE stream SET url_ref=?,status='ACTIVE' WHERE channel_id=? AND role='main'",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","stream write failed");return {};}
        sqlite3_bind_text(s,1,sourceRef.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,channelId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        sqlite3_step(s);const int changed=sqlite3_changes(db_);sqlite3_finalize(s);
        if(changed==0){if(!prepare(db_,"INSERT INTO stream(id,channel_id,role,url_ref,status) VALUES(?,?,'main',?,'ACTIVE')",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","stream write failed");return {};}sqlite3_bind_text(s,1,newId().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,channelId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,sourceRef.toUtf8().constData(),-1,SQLITE_TRANSIENT);if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","stream write failed");return {};}sqlite3_finalize(s);}
        if(!prepare(db_,"INSERT OR IGNORE INTO recording_policy(id,channel_id,mode,retention_days,quota_bytes,version) VALUES(?,?,'hybrid',7,10737418240,1)",&s,nullptr)){exec(db_,"ROLLBACK;",nullptr);err(e,"INTERNAL","policy write failed");return {};}sqlite3_bind_text(s,1,newId().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,channelId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(s);sqlite3_finalize(s);
        if(!exec(db_,"COMMIT;",nullptr)){err(e,"INTERNAL","commit failed");return {};}
        audit(requester,"DEVICE_UPSERT","DEVICE",deviceId,"SUCCESS",externalId);
        {
            sqlite3_stmt* node=nullptr;
            const QString nodeId="node-device-"+deviceId;
            if(prepare(db_,"INSERT INTO topology_node(id,site_id,area_id,node_kind,ref_type,ref_id,display_name,protocol,preview_mode,status,remark,metadata_json,created_at,updated_at) VALUES(?,?,?,'CAMERA','DEVICE',?,?,?,'VIDEO',?,'','{}',?,?) ON CONFLICT(ref_type,ref_id) DO UPDATE SET site_id=excluded.site_id,area_id=excluded.area_id,display_name=excluded.display_name,protocol=excluded.protocol,status=excluded.status,updated_at=excluded.updated_at",&node,nullptr)){
                sqlite3_bind_text(node,1,nodeId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(node,2,siteId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(node,3,areaId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(node,4,deviceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(node,5,name.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(node,6,protocol.toLower().toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(node,7,health.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(node,8,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(node,9,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(node);sqlite3_finalize(node);
            }
            sqlite3_stmt* conn=nullptr;
            const QString connId="conn-device-"+deviceId;
            const QString connectorId=(protocol.compare("onvif",Qt::CaseInsensitive)==0)?"onvif":(protocol.compare("rtsp",Qt::CaseInsensitive)==0)?"rtsp":(protocol.compare("modbus",Qt::CaseInsensitive)==0||protocol.compare("modbus_tcp",Qt::CaseInsensitive)==0)?"modbus_tcp":(protocol.compare("opcua",Qt::CaseInsensitive)==0)?"opcua":(protocol.compare("mqtt",Qt::CaseInsensitive)==0)?"mqtt":"external_adapter";
            const QString config=QString::fromUtf8(QJsonDocument(QJsonObject{{"address",address},{"port",port},{"externalId",externalId}}).toJson(QJsonDocument::Compact));
            if(prepare(db_,"INSERT INTO connector_instance(id,connector_id,site_id,area_id,source_id,device_id,display_name,config_json,point_mapping_json,status,last_error_code,created_at,updated_at) VALUES(?,?,?,?,?,?,?,?,'{}',?,'',?,?) ON CONFLICT(id) DO UPDATE SET connector_id=excluded.connector_id,site_id=excluded.site_id,area_id=excluded.area_id,device_id=excluded.device_id,display_name=excluded.display_name,config_json=excluded.config_json,status=excluded.status,updated_at=excluded.updated_at",&conn,nullptr)){
                sqlite3_bind_text(conn,1,connId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(conn,2,connectorId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(conn,3,siteId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(conn,4,areaId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(conn,5,"",-1,SQLITE_TRANSIENT);sqlite3_bind_text(conn,6,deviceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(conn,7,name.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(conn,8,config.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(conn,9,health.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(conn,10,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(conn,11,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(conn);sqlite3_finalize(conn);
            }
        }
        emitSituationEvent(siteId,created?"DEVICE_IMPORTED":"DEVICE_UPDATED",deviceId,"low",created?"device-created":"device-updated",QJsonObject{{"displayName",name},{"protocol",protocol},{"healthStatus",health}});
        return QJsonObject{{"deviceId",deviceId},{"channelId",channelId},{"created",created}};
    }
    if(method=="topology.device.update"){
        const QString deviceId=p.value("deviceId").toString(),name=p.value("name").toString().trimmed(),health=p.value("healthStatus").toString("ONLINE");
        if(deviceId.isEmpty()||name.isEmpty()){err(e,"BAD_REQUEST","deviceId and name are required");return {};}
        sqlite3_stmt* s=nullptr;QString siteId;if(!prepare(db_,"SELECT s.id FROM device d JOIN area a ON a.id=d.area_id JOIN site s ON s.id=a.site_id WHERE d.id=?",&s,nullptr)){err(e,"INTERNAL","device lookup failed");return {};}
        sqlite3_bind_text(s,1,deviceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);if(sqlite3_step(s)==SQLITE_ROW)siteId=text(s,0);sqlite3_finalize(s);
        if(siteId.isEmpty()){err(e,"NOT_FOUND","device not found");return {};}
        if(!authorize(requester,"device.manage",siteId,e))return {};
        const QString ts=now();if(!prepare(db_,"UPDATE device SET name=?,health_status=?,updated_at=? WHERE id=?",&s,nullptr)){err(e,"INTERNAL","device update failed");return {};}
        sqlite3_bind_text(s,1,name.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,health.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,deviceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
        if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);err(e,"INTERNAL","device update failed");return {};}sqlite3_finalize(s);
        const QString channelId=p.value("channelId").toString(),channelName=p.value("channelName").toString();
        if(!channelId.isEmpty()&&!channelName.isEmpty()){
            if(!prepare(db_,"UPDATE channel SET name=?,status=?,updated_at=? WHERE id=? AND device_id=?",&s,nullptr)){err(e,"INTERNAL","channel update failed");return {};}
            sqlite3_bind_text(s,1,channelName.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,2,health.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,3,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,4,channelId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(s,5,deviceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
            if(sqlite3_step(s)!=SQLITE_DONE){sqlite3_finalize(s);err(e,"INTERNAL","channel update failed");return {};}sqlite3_finalize(s);
        }
        audit(requester,"DEVICE_UPDATE","DEVICE",deviceId,"SUCCESS",name);
        {
            sqlite3_stmt* node=nullptr;
            if(prepare(db_,"UPDATE topology_node SET display_name=?,status=?,updated_at=? WHERE ref_type='DEVICE' AND ref_id=?",&node,nullptr)){
                sqlite3_bind_text(node,1,name.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(node,2,health.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(node,3,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(node,4,deviceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(node);sqlite3_finalize(node);
            }
            sqlite3_stmt* conn=nullptr;
            if(prepare(db_,"UPDATE connector_instance SET display_name=?,status=?,updated_at=? WHERE device_id=?",&conn,nullptr)){
                sqlite3_bind_text(conn,1,name.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(conn,2,health.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(conn,3,ts.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_bind_text(conn,4,deviceId.toUtf8().constData(),-1,SQLITE_TRANSIENT);sqlite3_step(conn);sqlite3_finalize(conn);
            }
        }
        emitSituationEvent(siteId,"DEVICE_UPDATED",deviceId,"low","device-updated",QJsonObject{{"displayName",name},{"healthStatus",health}});
        return QJsonObject{{"updated",true},{"deviceId",deviceId}};
    }
    const QString channelId=p.value("channelId").toString();
    QString q="SELECT c.id,c.name,c.channel_code,c.status,s.id,s.name,d.name,"
              "COALESCE((SELECT st.url_ref FROM stream st WHERE st.channel_id=c.id AND st.role='main' ORDER BY st.rowid LIMIT 1),'') "
              "FROM channel c JOIN device d ON d.id=c.device_id JOIN area a ON a.id=d.area_id JOIN site s ON s.id=a.site_id";
    if(!isRoot(requester)) q+=" JOIN user_site_scope us ON us.site_id=s.id AND us.user_id=? ";
    if(!channelId.isEmpty()) q+=" WHERE c.id=? ";
    q+=" ORDER BY c.channel_code";
    sqlite3_stmt* s=nullptr;if(!prepare(db_,q,&s,nullptr)){err(e,"INTERNAL","channel query failed");return {};}
    int idx=1;if(!isRoot(requester))sqlite3_bind_text(s,idx++,requester.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    if(!channelId.isEmpty())sqlite3_bind_text(s,idx++,channelId.toUtf8().constData(),-1,SQLITE_TRANSIENT);
    QJsonArray out;while(sqlite3_step(s)==SQLITE_ROW)out.append(QJsonObject{{"id",text(s,0)},{"name",text(s,1)},{"code",text(s,2)},{"status",text(s,3)},{"siteId",text(s,4)},{"siteName",text(s,5)},{"deviceName",text(s,6)},{"sourceRef",text(s,7)}});sqlite3_finalize(s);
    if(method=="topology.channel.get"){if(out.isEmpty()){err(e,"NOT_FOUND","channel not found");return {};}return out.first().toObject();}
    if(method=="topology.channels")return QJsonObject{{"channels",out}};
    err(e,"BAD_REQUEST","unknown topology method");return {};
}

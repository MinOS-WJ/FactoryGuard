#include "fg_device.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QMutex>
#include <QSet>
#include <QUuid>
#include <windows.h>
#include <dpapi.h>
#include <cstdio>

struct AgentContext { QString siteId; QSet<QString> tools; qint64 expiresAt=0; };
static QMutex g_contextMutex;
static QMap<QString,AgentContext> g_contexts;

static bool validContext(const QJsonObject& p,const QString& tool,QString* site=nullptr){
    const QString token=p.value("contextToken").toString();QMutexLocker lock(&g_contextMutex);auto it=g_contexts.find(token);
    if(it==g_contexts.end()||it->expiresAt<QDateTime::currentSecsSinceEpoch()||!it->tools.contains(tool))return false;
    if(site)*site=it->siteId;return true;
}
static QByteArray protectTicket(const QByteArray& plain,QString* error=nullptr){
    DATA_BLOB in{(DWORD)plain.size(),(BYTE*)plain.constData()},out{};
    if(!CryptProtectData(&in,L"FactoryGuardDevice",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out)){if(error)*error=QString("CryptProtectData %1").arg(GetLastError());return {};}
    QByteArray r((char*)out.pbData,out.cbData);LocalFree(out.pbData);return r;
}
static QString sourceFor(const QString& channel){
    if(channel=="ch-1")return "rtsp://127.0.0.1:8554/ch1";if(channel=="ch-2")return "rtsp://127.0.0.1:8554/ch2";
    if(channel=="ch-3")return "rtsp://127.0.0.1:8554/ch3";if(channel=="ch-4")return "rtsp://127.0.0.1:8554/ch4";return {};
}
static QJsonObject doctor(){
    return QJsonObject{{"module","fg-device"},{"version","0.1.0"},{"pid",(double)GetCurrentProcessId()},{"status","READY"},
        {"started_at",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"checks",QJsonArray{QJsonObject{{"name","ticket_crypto"},{"status","OK"},{"message",""}},QJsonObject{{"name","simulator_map"},{"status","OK"},{"message","4 channels"}}}},
        {"dependencies",QJsonArray()},{"last_error",QJsonValue(QJsonValue::Null)},
        {"capabilities",QJsonArray{"device.media_ticket","event.candidate","device.health","agent.tool_query"}},
        {"metrics",QJsonObject{{"configuredChannels",4},{"activeSessions",0}}}};
}
static bool readExact(HANDLE h,char* d,DWORD n){DWORD t=0;while(t<n){DWORD g=0;if(!ReadFile(h,d+t,n-t,&g,nullptr)||!g)return false;t+=g;}return true;}
static bool writeExact(HANDLE h,const char* d,DWORD n){DWORD t=0;while(t<n){DWORD w=0;if(!WriteFile(h,d+t,n-t,&w,nullptr)||!w)return false;t+=w;}return true;}
static bool readFrame(HANDLE h,QByteArray& p){unsigned char b[4];if(!readExact(h,(char*)b,4))return false;quint32 n=b[0]|((quint32)b[1]<<8)|((quint32)b[2]<<16)|((quint32)b[3]<<24);if(!n||n>1048576)return false;p.resize(n);return readExact(h,p.data(),n);}
static bool writeFrame(HANDLE h,const QByteArray& p){quint32 n=p.size();unsigned char b[4]={(unsigned char)(n&255),(unsigned char)((n>>8)&255),(unsigned char)((n>>16)&255),(unsigned char)((n>>24)&255)};return writeExact(h,(char*)b,4)&&writeExact(h,p.constData(),n);}
static QJsonObject handle(const QString& method,const QJsonObject& p,QJsonObject& error){
    if(method=="device.media_ticket"){
        const QString ch=p.value("channelId").toString(),src=sourceFor(ch);if(src.isEmpty()){error=QJsonObject{{"code","NOT_FOUND"},{"message","channel not found"},{"retryable",false}};return {};}
        QJsonObject claim{{"module","fg-media"},{"channelId",ch},{"sourceUrl",src},{"action",p.value("action").toString("preview")},{"nonce",QUuid::createUuid().toString(QUuid::WithoutBraces)},{"expiresAt",QDateTime::currentDateTimeUtc().addSecs(300).toSecsSinceEpoch()}};
        QString derr;QByteArray cipher=protectTicket(QJsonDocument(claim).toJson(QJsonDocument::Compact),&derr);if(cipher.isEmpty()){error=QJsonObject{{"code","INTERNAL"},{"message",derr},{"retryable",false}};return {};}
        return QJsonObject{{"ticket",QString::fromLatin1(cipher.toBase64())},{"channelId",ch},{"expiresInSeconds",300}};
    }
    if(method=="event.candidate"){
        const QString ch=p.value("channelId").toString();if(sourceFor(ch).isEmpty()){error=QJsonObject{{"code","NOT_FOUND"},{"message","channel not found"},{"retryable",false}};return {};}
        const QString eventId=QUuid::createUuid().toString(QUuid::WithoutBraces),ts=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        return QJsonObject{{"eventId",eventId},{"channelId",ch},{"eventType",p.value("eventType").toString("intrusion")},{"severity",p.value("severity").toString("high")},{"sourceType",p.value("sourceType").toString("rtsp")},{"sourceId","fg-device-simulator"},{"sourceOccurredAt",ts},{"effectiveEventTime",ts},{"rawCode",p.value("rawCode").toString("SIM-INTRUSION")},{"dedupKey",p.value("dedupKey").toString(QString("device:%1:%2:%3").arg(ch,p.value("eventType").toString("intrusion"),ts))}};
    }
    if(method=="event.ingest_external"||method=="device.control")return QJsonObject{{"accepted",true},{"channelId",p.value("channelId").toString()},{"observedAt",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
    if(method=="agent.tool_schema")return QJsonObject{{"tools",QJsonArray{QJsonObject{{"name","device.health"},{"description","Read channel online status"},{"inputSchema",QJsonObject{{"type","object"}}}}}}};
    if(method=="agent.context.install"){
        AgentContext c;c.siteId=p.value("siteId").toString();c.expiresAt=QDateTime::currentSecsSinceEpoch()+300;for(const auto& v:p.value("tools").toArray())c.tools.insert(v.toString());
        const QString token=QUuid::createUuid().toString(QUuid::WithoutBraces);QMutexLocker lock(&g_contextMutex);g_contexts[token]=c;return QJsonObject{{"token",token},{"expiresInSeconds",300}};
    }
    if(method=="agent.context.revoke"){QMutexLocker lock(&g_contextMutex);g_contexts.remove(p.value("token").toString());return QJsonObject{{"revoked",true}};}
    if(method=="agent.tool_query"){
        QString site;if(!validContext(p,"device.health",&site)){error=QJsonObject{{"code","FORBIDDEN"},{"message","agent context token invalid"},{"retryable",false}};return {};}
        QJsonArray data;for(int i=1;i<=4;++i)data.append(QJsonObject{{"channelId",QString("ch-%1").arg(i)},{"status","ONLINE"},{"siteId",site}});
        return QJsonObject{{"tool","device.health"},{"observedAt",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},{"data",data}};
    }
    error=QJsonObject{{"code","BAD_REQUEST"},{"message","unknown method"},{"retryable",false}};return {};
}
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);if(app.arguments().contains("--selftest")){QString err;auto t=protectTicket("selftest",&err);return t.isEmpty()?1:0;}
    HANDLE mutex=CreateMutexW(nullptr,FALSE,L"Local\\FactoryGuard.fg-device.singleton");if(!mutex||GetLastError()==ERROR_ALREADY_EXISTS)return 2;fprintf(stderr,"fg-device ready\n");bool stop=false;
    while(!stop){HANDLE pipe=CreateNamedPipeW(factoryguard::device::kPipeName,PIPE_ACCESS_DUPLEX,PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,1048576,1048576,5000,nullptr);if(pipe==INVALID_HANDLE_VALUE)break;if(!ConnectNamedPipe(pipe,nullptr)&&GetLastError()!=ERROR_PIPE_CONNECTED){CloseHandle(pipe);continue;}QByteArray frame;if(!readFrame(pipe,frame)){DisconnectNamedPipe(pipe);CloseHandle(pipe);continue;}QJsonDocument doc=QJsonDocument::fromJson(frame);QJsonValue id;QJsonObject result,error;if(!doc.isObject())error=QJsonObject{{"code","BAD_REQUEST"},{"message","invalid JSON"},{"retryable",false}};else{auto req=doc.object();id=req.value("id");const QString method=req.value("method").toString();if(method=="ping")result=QJsonObject{{"pong",true}};else if(method=="version.get")result=QJsonObject{{"module","fg-device"},{"version","0.1.0"}};else if(method=="doctor.get")result=doctor();else if(method=="shutdown"){result=QJsonObject{{"stopping",true}};stop=true;}else result=handle(method,req.value("params").toObject(),error);}QJsonObject response{{"jsonrpc","2.0"},{"id",id},{"result",error.isEmpty()?QJsonValue(result):QJsonValue(QJsonValue::Null)},{"error",error.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(error)}};writeFrame(pipe,QJsonDocument(response).toJson(QJsonDocument::Compact));FlushFileBuffers(pipe);DisconnectNamedPipe(pipe);CloseHandle(pipe);}if(mutex)CloseHandle(mutex);return 0;
}



#include "data_store.h"
#include <QCoreApplication>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCommandLineParser>
#include <QUuid>
#include <windows.h>
#include <cstdio>

static bool readExact(HANDLE h, char* data, DWORD size) {
    DWORD total=0;
    while(total<size){DWORD got=0;if(!ReadFile(h,data+total,size-total,&got,nullptr)||got==0)return false;total+=got;}
    return true;
}
static bool writeExact(HANDLE h, const char* data, DWORD size) {
    DWORD total=0;
    while(total<size){DWORD wrote=0;if(!WriteFile(h,data+total,size-total,&wrote,nullptr)||wrote==0)return false;total+=wrote;}
    return true;
}
static bool readFrame(HANDLE h,QByteArray& payload){
    unsigned char lenb[4];if(!readExact(h,reinterpret_cast<char*>(lenb),4))return false;
    const quint32 len=static_cast<quint32>(lenb[0])|(static_cast<quint32>(lenb[1])<<8)|(static_cast<quint32>(lenb[2])<<16)|(static_cast<quint32>(lenb[3])<<24);
    if(len==0||len>1024*1024)return false;payload.resize(static_cast<int>(len));return readExact(h,payload.data(),len);
}
static bool writeFrame(HANDLE h,const QByteArray& payload){
    const quint32 len=static_cast<quint32>(payload.size());unsigned char b[4]={static_cast<unsigned char>(len&0xff),static_cast<unsigned char>((len>>8)&0xff),static_cast<unsigned char>((len>>16)&0xff),static_cast<unsigned char>((len>>24)&0xff)};
    return writeExact(h,reinterpret_cast<char*>(b),4)&&writeExact(h,payload.constData(),len);
}
static QByteArray responseJson(const QJsonValue& id,const QJsonObject& result,const ProjectError& error){
    QJsonObject out{{"jsonrpc","2.0"},{"id",id},{"result",error.isError()?QJsonValue(QJsonValue::Null):QJsonValue(result)}};
    if(error.isError())out["error"]=QJsonObject{{"code",error.code},{"message",error.message},{"retryable",error.retryable},{"details",error.details}};else out["error"]=QJsonValue(QJsonValue::Null);
    return QJsonDocument(out).toJson(QJsonDocument::Compact);
}
static QString argValue(int argc,char** argv,const QString& name){for(int i=0;i<argc-1;++i)if(QString::fromLocal8Bit(argv[i])==name)return QString::fromLocal8Bit(argv[i+1]);return {};}

int main(int argc,char** argv){
    QCoreApplication app(argc,argv);QCoreApplication::setApplicationName("fg-data");
    if(app.arguments().contains("--selftest")){
        const QString base=argValue(argc,argv,"--data-dir").isEmpty()?QDir::temp().filePath("fg-data-selftest"):argValue(argc,argv,"--data-dir");
        const QString dir=QDir(base).filePath("run-"+QUuid::createUuid().toString(QUuid::WithoutBraces));QDir().mkpath(dir);
        bool ok=false;QString error;{DataStore store(dir);ok=store.selftest(&error);}QDir(dir).removeRecursively();
        if(!ok)fprintf(stderr,"fg-data selftest failed: %s\n",error.toUtf8().constData());
        return ok?0:1;
    }
    HANDLE mutex=CreateMutexW(nullptr,FALSE,L"Local\\FactoryGuard.fg-data.singleton");
    if(!mutex||GetLastError()==ERROR_ALREADY_EXISTS){fprintf(stderr,"fg-data already running\n");return 2;}
    const QString dataDir=argValue(argc,argv,"--data-dir").isEmpty()?QDir::current().filePath("data"):argValue(argc,argv,"--data-dir");
    DataStore store(dataDir);QString openError;if(!store.open(&openError)){fprintf(stderr,"fg-data open failed: %s\n",openError.toUtf8().constData());return 3;}
    fprintf(stderr,"fg-data ready dataDir=%s\n",dataDir.toUtf8().constData());
    bool stop=false;
    while(!stop){
        HANDLE pipe=CreateNamedPipeW(L"\\\\.\\pipe\\factoryguard-data",PIPE_ACCESS_DUPLEX,PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,1024*1024,1024*1024,5000,nullptr);
        if(pipe==INVALID_HANDLE_VALUE){fprintf(stderr,"CreateNamedPipe failed: %lu\n",GetLastError());break;}
        const BOOL connected=ConnectNamedPipe(pipe,nullptr);
        if(!connected&&GetLastError()!=ERROR_PIPE_CONNECTED){CloseHandle(pipe);continue;}
        QByteArray frame;if(!readFrame(pipe,frame)){DisconnectNamedPipe(pipe);CloseHandle(pipe);continue;}
        QJsonParseError parse;const QJsonDocument doc=QJsonDocument::fromJson(frame,&parse);
        QJsonValue id(QJsonValue::Null);ProjectError error;
        if(parse.error!=QJsonParseError::NoError||!doc.isObject()){error.code="BAD_REQUEST";error.message="invalid JSON frame";}
        else{
            const QJsonObject req=doc.object();id=req.value("id");const QString method=req.value("method").toString();const QJsonObject params=req.value("params").toObject();const QJsonObject meta=req.value("meta").toObject();
            if(method=="shutdown"){stop=true;}
            else {QJsonObject result=store.dispatch(method,params,meta,error);if(!error.isError())writeFrame(pipe,responseJson(id,result,error));}
        }
        if(stop){QJsonObject result{{"stopping",true}};writeFrame(pipe,responseJson(id,result,error));FlushFileBuffers(pipe);DisconnectNamedPipe(pipe);CloseHandle(pipe);break;}
        if(error.isError())writeFrame(pipe,responseJson(id,{},error));
        FlushFileBuffers(pipe);DisconnectNamedPipe(pipe);CloseHandle(pipe);
    }
    if(mutex)CloseHandle(mutex);return 0;
}






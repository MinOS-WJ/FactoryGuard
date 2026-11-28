#include "media_service.h"
#include "fg_media.h"
#include <QCoreApplication>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <windows.h>
#include <cstdio>
extern "C" {
#include <libavutil/avutil.h>
}
static bool readExact(HANDLE h,char* d,DWORD n){DWORD t=0;while(t<n){DWORD g=0;if(!ReadFile(h,d+t,n-t,&g,nullptr)||!g)return false;t+=g;}return true;}
static bool writeExact(HANDLE h,const char* d,DWORD n){DWORD t=0;while(t<n){DWORD w=0;if(!WriteFile(h,d+t,n-t,&w,nullptr)||!w)return false;t+=w;}return true;}
static bool readFrame(HANDLE h,QByteArray& p){unsigned char b[4];if(!readExact(h,(char*)b,4))return false;quint32 n=b[0]|((quint32)b[1]<<8)|((quint32)b[2]<<16)|((quint32)b[3]<<24);if(!n||n>1048576)return false;p.resize(n);return readExact(h,p.data(),n);}static bool writeFrame(HANDLE h,const QByteArray& p){quint32 n=p.size();unsigned char b[4]={(unsigned char)(n&255),(unsigned char)((n>>8)&255),(unsigned char)((n>>16)&255),(unsigned char)((n>>24)&255)};return writeExact(h,(char*)b,4)&&writeExact(h,p.constData(),n);}static QString arg(int argc,char**argv,const QString& n){for(int i=0;i<argc-1;++i)if(QString::fromLocal8Bit(argv[i])==n)return QString::fromLocal8Bit(argv[i+1]);return {};}
int main(int argc,char** argv){QCoreApplication app(argc,argv);if(app.arguments().contains("--selftest")){MediaService s(QDir::temp().filePath("fg-media-selftest"));QString e;return s.selftest(&e)?0:1;}HANDLE mutex=CreateMutexW(nullptr,FALSE,L"Local\\FactoryGuard.fg-media.singleton");if(!mutex||GetLastError()==ERROR_ALREADY_EXISTS)return 2;QString dir=arg(argc,argv,"--data-dir");if(dir.isEmpty())dir=QDir::current().filePath("data/media");MediaService service(dir);fprintf(stderr,"fg-media ready dataDir=%s ffmpeg=%s\n",dir.toUtf8().constData(),/*keep logs free of source credentials*/"direct-libav");bool stop=false;while(!stop){HANDLE pipe=CreateNamedPipeW(factoryguard::media::kPipeName,PIPE_ACCESS_DUPLEX,PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,1048576,1048576,5000,nullptr);if(pipe==INVALID_HANDLE_VALUE)break;if(!ConnectNamedPipe(pipe,nullptr)&&GetLastError()!=ERROR_PIPE_CONNECTED){CloseHandle(pipe);continue;}QByteArray frame;if(!readFrame(pipe,frame)){DisconnectNamedPipe(pipe);CloseHandle(pipe);continue;}QJsonDocument doc=QJsonDocument::fromJson(frame);QJsonValue id;QJsonObject result,error;QByteArray binary;if(!doc.isObject())error=QJsonObject{{"code","BAD_REQUEST"},{"message","invalid JSON"},{"retryable",false}};else{auto req=doc.object();id=req.value("id");const QString method=req.value("method").toString();if(method=="ping")result=QJsonObject{{"pong",true}};else if(method=="version.get")result=QJsonObject{{"module","fg-media"},{"version","0.1.0"},{"ffmpeg",QString::fromLatin1(av_version_info())}};else if(method=="doctor.get")result=service.doctor();else if(method=="shutdown"){result=QJsonObject{{"stopping",true}};stop=true;}else{MediaError me;result=service.handle(method,req.value("params").toObject(),me,binary);if(me.isError())error=QJsonObject{{"code",me.code},{"message",me.message},{"retryable",me.retryable}};}}if(binary.size()>0)result["binaryLength"]=binary.size();QJsonObject response{{"jsonrpc","2.0"},{"id",id},{"result",error.isEmpty()?QJsonValue(result):QJsonValue(QJsonValue::Null)},{"error",error.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(error)}};writeFrame(pipe,QJsonDocument(response).toJson(QJsonDocument::Compact));if(binary.size()>0)writeFrame(pipe,binary);FlushFileBuffers(pipe);DisconnectNamedPipe(pipe);CloseHandle(pipe);}if(mutex)CloseHandle(mutex);return 0;}




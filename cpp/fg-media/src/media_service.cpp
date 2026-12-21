#include "media_service.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <QCoreApplication>
#include <QUuid>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <openssl/evp.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <vector>
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/opt.h>
}
static QString avError(int err){char buf[256]{};av_strerror(err,buf,sizeof(buf));return QString::fromUtf8(buf);}
static int interruptCallback(void* opaque){auto* stop=static_cast<std::atomic<bool>*>(opaque);return stop&&stop->load()?1:0;}
static QByteArray ticketMasterKey(QString* error){
    QString path=qEnvironmentVariable("FG_TICKET_KEY_FILE");
    if(path.isEmpty()){
        const QString dataDir=qEnvironmentVariable("FG_DATA_DIR");
        path=(dataDir.isEmpty()?QDir::currentPath():dataDir)+"/.factoryguard-ticket.key";
    }
    const QByteArray nativePath=QFile::encodeName(path);
    const int fd=::open(nativePath.constData(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if(fd<0){if(error)*error=QString("ticket key cannot be opened securely: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));return {};}
    struct stat status{};
    if(::fstat(fd,&status)!=0||!S_ISREG(status.st_mode)||status.st_uid!=::geteuid()
       ||(status.st_mode&07777)!=0600||status.st_size!=32){
        if(error)*error="ticket key must be an owned regular file with mode 0600 and exactly 32 bytes";
        ::close(fd);return {};
    }
    QByteArray key(32,Qt::Uninitialized);qsizetype total=0;
    while(total<key.size()){
        const ssize_t count=::read(fd,key.data()+total,key.size()-total);
        if(count<0&&errno==EINTR)continue;
        if(count<=0){if(error)*error="ticket key cannot be read completely";::close(fd);return {};}
        total+=count;
    }
    ::close(fd);return key;
}

static QByteArray unprotect(const QString& b64,QString* error=nullptr){
    const QByteArray cipher=QByteArray::fromBase64(b64.toLatin1());
    if(cipher.size()<32||!cipher.startsWith("FGT1")){if(error)*error="invalid ticket envelope";return {};}
    const QByteArray key=ticketMasterKey(error);if(key.size()!=32)return {};
    const QByteArray nonce=cipher.mid(4,12),tag=cipher.mid(16,16),payload=cipher.mid(32);
    EVP_CIPHER_CTX* ctx=EVP_CIPHER_CTX_new();if(!ctx){if(error)*error="cipher init failed";return {};}
    QByteArray plain(payload.size(),Qt::Uninitialized);int first=0,last=0;bool ok=EVP_DecryptInit_ex(ctx,EVP_aes_256_gcm(),nullptr,nullptr,nullptr)==1
        &&EVP_CIPHER_CTX_ctrl(ctx,EVP_CTRL_GCM_SET_IVLEN,nonce.size(),nullptr)==1
        &&EVP_DecryptInit_ex(ctx,nullptr,nullptr,reinterpret_cast<const unsigned char*>(key.constData()),reinterpret_cast<const unsigned char*>(nonce.constData()))==1
        &&EVP_DecryptUpdate(ctx,reinterpret_cast<unsigned char*>(plain.data()),&first,reinterpret_cast<const unsigned char*>(payload.constData()),payload.size())==1
        &&EVP_CIPHER_CTX_ctrl(ctx,EVP_CTRL_GCM_SET_TAG,tag.size(),const_cast<char*>(tag.constData()))==1
        &&EVP_DecryptFinal_ex(ctx,reinterpret_cast<unsigned char*>(plain.data())+first,&last)==1;
    EVP_CIPHER_CTX_free(ctx);if(!ok){if(error)*error="ticket authentication failed";return {};}
    plain.resize(first+last);return plain;
}

static void setStatus(QMutex& m,QString& target,const QString& value){QMutexLocker lock(&m);target=value;}
static bool playlistHasMediaSegment(const QByteArray& playlist){
    const QString text=QString::fromUtf8(playlist);
    for(const QString& raw:text.split('\n')){
        const QString line=raw.trimmed();
        if(line.isEmpty()||line.startsWith('#'))continue;
        if(line.contains(".ts",Qt::CaseInsensitive)||line.contains(".m4s",Qt::CaseInsensitive))return true;
    }
    return false;
}
struct HlsStreamSelection {
    int video=-1;
    int audio=-1;
};
struct HlsStreamDescriptor {
    AVMediaType type=AVMEDIA_TYPE_UNKNOWN;
    AVCodecID codecId=AV_CODEC_ID_NONE;
};
static bool selectHlsStreams(const std::vector<HlsStreamDescriptor>& streams,HlsStreamSelection* selected,QString* error){
    *selected={};
    int videoCount=0,audioCount=0;
    for(std::size_t i=0;i<streams.size();++i){
        const HlsStreamDescriptor& stream=streams[i];
        if(stream.type==AVMEDIA_TYPE_VIDEO){if(videoCount++==0)selected->video=static_cast<int>(i);}
        else if(stream.type==AVMEDIA_TYPE_AUDIO){if(audioCount++==0)selected->audio=static_cast<int>(i);}
    }
    if(selected->video<0){if(error)*error="HLS input has no video stream";return false;}
    if(videoCount>1){if(error)*error="HLS input has multiple video streams";return false;}
    if(audioCount>1){if(error)*error="HLS input has multiple audio streams";return false;}
    if(selected->audio>=0){
        const AVCodecID audioCodec=streams[selected->audio].codecId;
        if(audioCodec!=AV_CODEC_ID_AAC){
            if(error)*error=QString("HLS currently requires AAC audio, got %1").arg(avcodec_get_name(audioCodec));
            return false;
        }
    }
    return true;
}
static bool hlsStreamSelectionSelftest(QString* error){
    HlsStreamSelection selected;
    bool ok=selectHlsStreams({{AVMEDIA_TYPE_VIDEO,AV_CODEC_ID_H264},{AVMEDIA_TYPE_AUDIO,AV_CODEC_ID_AAC}},&selected,nullptr)&&selected.video==0&&selected.audio==1;
    if(!ok){if(error)*error="HLS AAC stream selection failed";return false;}
    ok=selectHlsStreams({{AVMEDIA_TYPE_VIDEO,AV_CODEC_ID_H264}},&selected,nullptr)&&selected.video==0&&selected.audio<0;
    if(!ok){if(error)*error="video-only HLS stream selection failed";return false;}
    ok=!selectHlsStreams({{AVMEDIA_TYPE_VIDEO,AV_CODEC_ID_H264},{AVMEDIA_TYPE_AUDIO,AV_CODEC_ID_PCM_ALAW}},&selected,nullptr);
    if(!ok){if(error)*error="unsupported HLS audio was accepted";return false;}
    ok=!selectHlsStreams({{AVMEDIA_TYPE_AUDIO,AV_CODEC_ID_AAC}},&selected,nullptr);
    if(!ok){if(error)*error="audio-only HLS input was accepted";return false;}
    return true;
}
MediaService::MediaService(QString dir):dataDir_(std::move(dir)),startedAt_(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)){QDir().mkpath(dataDir_+"/hls");QDir().mkpath(dataDir_+"/evidence");avformat_network_init();}
MediaService::~MediaService(){QList<QSharedPointer<StreamSession>> ss;QList<QSharedPointer<ClipTask>> cs;{QMutexLocker lock(&mutex_);ss=sessions_.values();cs=clips_.values();}for(auto& s:ss)s->stop=true;for(auto& c:cs)c->stop=true;for(auto& s:ss)if(s->worker.joinable())s->worker.join();for(auto& c:cs)if(c->worker.joinable())c->worker.join();avformat_network_deinit();}
bool MediaService::selftest(QString* error){if(avformat_version()==0){if(error)*error="libavformat unavailable";return false;}if(playlistHasMediaSegment(QByteArray("#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n"))){if(error)*error="empty HLS playlist accepted";return false;}if(!playlistHasMediaSegment(QByteArray("#EXTM3U\n#EXT-X-TARGETDURATION:2\n#EXTINF:2.000000,\nseg_00001.ts\n"))){if(error)*error="ready HLS playlist rejected";return false;}if(!hlsStreamSelectionSelftest(error))return false;const QString probe=QDir::temp().filePath("fg-media-ticket-test");QFile f(probe);if(!f.open(QIODevice::WriteOnly)){if(error)*error="temp file unavailable";return false;}f.write("ok");f.close();f.remove();return true;}

void MediaService::runStream(QSharedPointer<StreamSession> s){
    const QString playlist=s->playlist;
    while(!s->stop){
        AVDictionary* inOpts=nullptr;av_dict_set(&inOpts,"rtsp_transport","tcp",0);av_dict_set(&inOpts,"stimeout","5000000",0);av_dict_set(&inOpts,"rw_timeout","5000000",0);
        QString source;{QMutexLocker lock(&mutex_);source=s->lastError;/* source is stored separately in status map via playlist meta only */}
        QJsonObject claimDoc;QByteArray claimPlain;QString tErr;
        // Source is retained in channelScratch through dynamic property-like map entry below.
        // The caller places it in a dedicated QMap value before thread start.
        // Fallback comes from a side map keyed by session id in handle(); it is recovered here via a session URL map.
        extern QMutex g_sourceMutex; extern QMap<QString,QString> g_sources;
        {QMutexLocker lock(&g_sourceMutex);source=g_sources.value(s->id);}
        AVFormatContext* input=avformat_alloc_context();if(!input){av_dict_free(&inOpts);setStatus(mutex_,s->status,"FAILED");return;}input->interrupt_callback.callback=interruptCallback;input->interrupt_callback.opaque=&s->stop;int rc=avformat_open_input(&input,source.toUtf8().constData(),nullptr,&inOpts);av_dict_free(&inOpts);
        if(rc<0){setStatus(mutex_,s->status,"RECONNECTING");{QMutexLocker lock(&mutex_);s->lastError=avError(rc);}s->reconnectCount++;for(int i=0;i<20&&!s->stop;++i)std::this_thread::sleep_for(std::chrono::milliseconds(100));continue;}
        rc=avformat_find_stream_info(input,nullptr);if(rc<0){avformat_close_input(&input);setStatus(mutex_,s->status,"RECONNECTING");{QMutexLocker lock(&mutex_);s->lastError=avError(rc);}s->reconnectCount++;continue;}
        AVFormatContext* output=nullptr;rc=avformat_alloc_output_context2(&output,nullptr,"hls",playlist.toUtf8().constData());if(rc<0||!output){avformat_close_input(&input);setStatus(mutex_,s->status,"FAILED");{QMutexLocker lock(&mutex_);s->lastError="cannot create HLS output";}return;}
        std::vector<HlsStreamDescriptor> availableStreams;availableStreams.reserve(input->nb_streams);
        for(unsigned i=0;i<input->nb_streams;++i)availableStreams.push_back({input->streams[i]->codecpar->codec_type,input->streams[i]->codecpar->codec_id});
        HlsStreamSelection selected;QString selectionError;QVector<int> streamMap;
        if(!selectHlsStreams(availableStreams,&selected,&selectionError)){avformat_free_context(output);avformat_close_input(&input);setStatus(mutex_,s->status,"FAILED");{QMutexLocker lock(&mutex_);s->lastError=selectionError;}return;}
        for(const int inputIndex:{selected.video,selected.audio}){if(inputIndex<0)continue;AVStream* in=input->streams[inputIndex];AVStream* out=avformat_new_stream(output,nullptr);if(!out){rc=-1;break;}if(avcodec_parameters_copy(out->codecpar,in->codecpar)<0){rc=-1;break;}out->codecpar->codec_tag=0;out->time_base=in->time_base;streamMap.append(inputIndex);}
        if(rc<0){avformat_free_context(output);avformat_close_input(&input);setStatus(mutex_,s->status,"FAILED");{QMutexLocker lock(&mutex_);s->lastError="cannot map streams";}return;}
        AVDictionary* outOpts=nullptr;av_dict_set(&outOpts,"hls_time","2",0);av_dict_set(&outOpts,"hls_list_size","60",0);av_dict_set(&outOpts,"hls_flags","append_list+delete_segments+omit_endlist",0);av_dict_set(&outOpts,"hls_segment_type","mpegts",0);av_dict_set(&outOpts,"hls_segment_filename",(s->directory+"/seg_%05d.ts").toUtf8().constData(),0);
        if(!(output->oformat->flags&AVFMT_NOFILE)){rc=avio_open(&output->pb,playlist.toUtf8().constData(),AVIO_FLAG_WRITE);}
        if(rc>=0)rc=avformat_write_header(output,&outOpts);av_dict_free(&outOpts);
        if(rc<0){if(output->pb)avio_closep(&output->pb);avformat_free_context(output);avformat_close_input(&input);setStatus(mutex_,s->status,"FAILED");{QMutexLocker lock(&mutex_);s->lastError=avError(rc);}return;}
        {QMutexLocker lock(&mutex_);s->status="RUNNING";s->lastError.clear();}
        AVPacket* pkt=av_packet_alloc();while(!s->stop&&av_read_frame(input,pkt)>=0){const int inIndex=pkt->stream_index;int outIndex=streamMap.indexOf(inIndex);if(outIndex<0){av_packet_unref(pkt);continue;}AVStream* in=input->streams[inIndex];AVStream* out=output->streams[outIndex];av_packet_rescale_ts(pkt,in->time_base,out->time_base);pkt->stream_index=outIndex;pkt->pos=-1;if(pkt->dts==AV_NOPTS_VALUE&&pkt->pts!=AV_NOPTS_VALUE)pkt->dts=pkt->pts;rc=av_interleaved_write_frame(output,pkt);av_packet_unref(pkt);if(rc<0){break;}}
        av_packet_free(&pkt);av_write_trailer(output);if(output->pb)avio_closep(&output->pb);avformat_free_context(output);avformat_close_input(&input);
        if(s->stop)break;setStatus(mutex_,s->status,"RECONNECTING");{QMutexLocker lock(&mutex_);s->lastError=rc<0?avError(rc):"stream ended";}s->reconnectCount++;for(int i=0;i<20&&!s->stop;++i)std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    setStatus(mutex_,s->status,"STOPPED");
}

bool MediaService::remuxHlsToMp4(const QString& sourceDir,const QStringList& segments,const QString& output,QString* error,qint64* durationMs,double* durationSeconds){
    const QString listPath=sourceDir+"/clip_"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".m3u8";QFile list(listPath);if(!list.open(QIODevice::WriteOnly|QIODevice::Truncate)){if(error)*error="cannot write clip playlist";return false;}list.write("#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:0\n");for(const auto& seg:segments)list.write(QString("#EXTINF:2.0,\n%1\n").arg(seg).toUtf8());list.write("#EXT-X-ENDLIST\n");list.close();
    AVFormatContext* in=nullptr;int rc=avformat_open_input(&in,listPath.toUtf8().constData(),nullptr,nullptr);if(rc<0){if(error)*error="cannot open clip playlist: "+avError(rc);list.remove();return false;}rc=avformat_find_stream_info(in,nullptr);if(rc<0){avformat_close_input(&in);list.remove();if(error)*error="cannot inspect clip: "+avError(rc);return false;}
    AVFormatContext* out=nullptr;rc=avformat_alloc_output_context2(&out,nullptr,"mp4",output.toUtf8().constData());if(rc<0||!out){avformat_close_input(&in);list.remove();if(error)*error="cannot create mp4 output";return false;}out->avoid_negative_ts=AVFMT_AVOID_NEG_TS_MAKE_NON_NEGATIVE;QVector<int> map;for(unsigned i=0;i<in->nb_streams;++i){AVStream* is=in->streams[i];if(is->codecpar->codec_type!=AVMEDIA_TYPE_VIDEO)continue;AVStream* os=avformat_new_stream(out,nullptr);avcodec_parameters_copy(os->codecpar,is->codecpar);os->codecpar->codec_tag=0;os->time_base=is->time_base;map.append(i);}rc=avio_open(&out->pb,output.toUtf8().constData(),AVIO_FLAG_WRITE);if(rc>=0)rc=avformat_write_header(out,nullptr);if(rc<0){if(out->pb)avio_closep(&out->pb);avformat_free_context(out);avformat_close_input(&in);list.remove();if(error)*error="mp4 header failed: "+avError(rc);return false;}AVPacket* pkt=av_packet_alloc();int64_t nextTs=0;while(av_read_frame(in,pkt)>=0){int oi=map.indexOf(pkt->stream_index);if(oi<0){av_packet_unref(pkt);continue;}AVStream* is=in->streams[pkt->stream_index];AVStream* os=out->streams[oi];int64_t duration=pkt->duration>0?av_rescale_q(pkt->duration,is->time_base,os->time_base):1;if(duration<=0)duration=1;pkt->pts=nextTs;pkt->dts=nextTs;pkt->duration=duration;nextTs+=duration;pkt->stream_index=oi;pkt->pos=-1;rc=av_interleaved_write_frame(out,pkt);av_packet_unref(pkt);if(rc<0)break;}const double seconds=nextTs>0?av_q2d(out->streams[0]->time_base)*static_cast<double>(nextTs):0.0;av_packet_free(&pkt);av_write_trailer(out);if(out->pb)avio_closep(&out->pb);avformat_free_context(out);avformat_close_input(&in);list.remove();if(rc<0){if(error)*error="mp4 write failed: "+avError(rc);return false;}if(durationMs)*durationMs=(qint64)(seconds*1000.0);if(durationSeconds)*durationSeconds=seconds;return true;
}

void MediaService::runClip(QSharedPointer<ClipTask> c){
    const QDateTime occurred=QDateTime::fromString(c->occurredAt,Qt::ISODateWithMs);const qint64 targetMs=(occurred.isValid()?occurred:QDateTime::currentDateTimeUtc()).addSecs(c->postSeconds).toMSecsSinceEpoch();qint64 wait=targetMs-QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();while(wait>0&&!c->stop){std::this_thread::sleep_for(std::chrono::milliseconds(std::min<qint64>(wait,250)));wait=targetMs-QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();}
    QSharedPointer<StreamSession> session;{QMutexLocker lock(&mutex_);session=sessions_.value(c->sessionId);}
    if(!session){c->status="FAILED";c->lastError="no active HLS recording for channel";return;}
    QStringList segmentFiles;QList<double> durations;QFile mf(session->playlist);
    if(mf.open(QIODevice::ReadOnly)){const QStringList lines=QString::fromUtf8(mf.readAll()).split('\n');for(int i=0;i<lines.size();++i){const QString line=lines[i].trimmed();if(line.startsWith("#EXTINF:")){bool ok=false;double d=line.mid(8).section(',',0,0).toDouble(&ok);if(ok&&i+1<lines.size()){QString seg=lines[++i].trimmed();if(!seg.isEmpty()&&!seg.startsWith("#")){segmentFiles.append(seg);durations.append(d);}}}}mf.close();}
    if(segmentFiles.isEmpty()){c->status="FAILED";c->lastError="no HLS segments available";return;}
    double wanted=c->preSeconds+c->postSeconds,acc=0;int start=segmentFiles.size()-1;for(;start>=0;--start){acc+=durations[start];if(acc>=wanted)break;}if(start<0)start=0;QStringList selected=segmentFiles.mid(start);
    QString error;const QString rel="evidence/"+c->evidenceId+".mp4";const QString absolute=dataDir_+"/"+rel;QDir().mkpath(QFileInfo(absolute).path());qint64 durationMs=0;double durationSec=0;
    if(!remuxHlsToMp4(session->directory,selected,absolute,&error,&durationMs,&durationSec)){c->status="FAILED";c->lastError=error;return;}
    QFile f(absolute);if(!f.open(QIODevice::ReadOnly)){c->status="FAILED";c->lastError="cannot read generated evidence";return;}const QByteArray digest=QCryptographicHash::hash(f.readAll(),QCryptographicHash::Sha256).toHex();const qint64 size=f.size();f.close();
    c->objectKey=rel;c->result=QJsonObject{{"evidenceId",c->evidenceId},{"status","READY"},{"objectKey",rel},{"sha256",QString::fromLatin1(digest)},{"fileSize",(double)size},{"durationMs",(double)durationMs},{"coverageRatio",std::min(1.0,durationSec/(double)wanted)},{"actualStartedAt",occurred.addSecs(-c->preSeconds).toString(Qt::ISODateWithMs)},{"actualEndedAt",occurred.addSecs(c->postSeconds).toString(Qt::ISODateWithMs)}};c->status="READY";
}

QJsonObject MediaService::doctor(){QMutexLocker lock(&mutex_);int running=0,reconnecting=0;QJsonArray items;for(auto& s:sessions_.values()){if(s->status=="RUNNING")running++;if(s->status=="RECONNECTING")reconnecting++;items.append(QJsonObject{{"sessionId",s->id},{"channelId",s->channelId},{"status",s->status},{"reconnects",s->reconnectCount.load()},{"lastError",s->lastError}});}return QJsonObject{{"module","fg-media"},{"version","0.1.0"},{"pid",static_cast<double>(QCoreApplication::applicationPid())},{"status","READY"},{"started_at",startedAt_},{"checks",QJsonArray{QJsonObject{{"name","libav"},{"status","OK"},{"message",QString::fromLatin1(av_version_info())}},QJsonObject{{"name","storage"},{"status","OK"},{"message",""}}}},{"dependencies",QJsonArray()},{"last_error",QJsonValue(QJsonValue::Null)},{"capabilities",QJsonArray{"media.hls_open","media.hls_segment","media.clip_enqueue","media.evidence_open","recording.health"}},{"metrics",QJsonObject{{"activeSessions",sessions_.size()},{"runningSessions",running},{"reconnectingSessions",reconnecting},{"clipTasks",clips_.size()},{"ffmpegVersion",QString::fromLatin1(av_version_info())}}},{"sessions",items}};}

QMutex g_sourceMutex;QMap<QString,QString> g_sources;
QJsonObject MediaService::handle(const QString& method,const QJsonObject& p,MediaError& error,QByteArray& binary){
    if(method=="media.hls_open"){
        QString terr;QByteArray plain=unprotect(p.value("ticket").toString(),&terr);if(plain.isEmpty()){error={"FORBIDDEN",terr,false};return {};}QJsonObject claim=QJsonDocument::fromJson(plain).object();if(claim.value("module").toString()!="fg-media"||claim.value("expiresAt").toInteger()<QDateTime::currentSecsSinceEpoch()){error={"FORBIDDEN","ticket expired or invalid",false};return {};}const QString ch=claim.value("channelId").toString(),src=claim.value("sourceUrl").toString();if(ch.isEmpty()||!src.startsWith("rtsp://")){error={"BAD_REQUEST","ticket source invalid",false};return {};}
        {QMutexLocker lock(&mutex_);for(auto& existing:sessions_.values()){if(existing->channelId==ch&&existing->status!="FAILED"&&existing->status!="STOPPED")return QJsonObject{{"sessionId",existing->id},{"channelId",ch},{"status",existing->status},{"playlist","index.m3u8"}};}}
        auto s=QSharedPointer<StreamSession>::create();s->id=QUuid::createUuid().toString(QUuid::WithoutBraces);s->channelId=ch;s->directory=dataDir_+"/hls/"+s->id;s->playlist=s->directory+"/index.m3u8";s->startedAt=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);QDir().mkpath(s->directory);{QMutexLocker lock(&g_sourceMutex);g_sources[s->id]=src;}{QMutexLocker lock(&mutex_);sessions_[s->id]=s;}s->worker=std::thread(&MediaService::runStream,this,s);return QJsonObject{{"sessionId",s->id},{"channelId",ch},{"status","STARTING"},{"playlist","index.m3u8"}};
    }
    if(method=="media.hls_segment"){
        const QString sid=p.value("sessionId").toString(),name=p.value("name").toString("index.m3u8");QSharedPointer<StreamSession> s;QString sessionStatus;{QMutexLocker lock(&mutex_);s=sessions_.value(sid);if(s)sessionStatus=s->status;}if(!s){error={"NOT_FOUND","session not found",false};return {};}if(sessionStatus=="FAILED"){error={"NOT_FOUND","HLS session failed",false};return {};}if(name.contains("..")||name.contains('/')||name.contains('\\')){error={"BAD_REQUEST","invalid segment name",false};return {};}QFile f(s->directory+"/"+name);if(!f.open(QIODevice::ReadOnly)){error={"CONFLICT","HLS segment not ready",true};return {};}binary=f.readAll();f.close();const bool playlist=name.endsWith(".m3u8",Qt::CaseInsensitive);if(playlist&&!playlistHasMediaSegment(binary)){error={"CONFLICT","HLS playlist not ready",true};return {};}return QJsonObject{{"sessionId",sid},{"name",name},{"binaryLength",binary.size()},{"contentType",playlist?"application/vnd.apple.mpegurl":"video/mp2t"}};
    }
    if(method=="media.status"){QMutexLocker lock(&mutex_);QJsonArray sessions,clips;for(auto& s:sessions_.values())sessions.append(QJsonObject{{"sessionId",s->id},{"channelId",s->channelId},{"status",s->status},{"reconnects",s->reconnectCount.load()},{"lastError",s->lastError}});for(auto& c:clips_.values())clips.append(QJsonObject{{"taskId",c->id},{"evidenceId",c->evidenceId},{"channelId",c->channelId},{"status",c->status},{"lastError",c->lastError}});return QJsonObject{{"sessions",sessions},{"clips",clips}};}
    if(method=="media.clip_enqueue"){
        auto c=QSharedPointer<ClipTask>::create();c->id=QUuid::createUuid().toString(QUuid::WithoutBraces);c->evidenceId=p.value("evidenceId").toString();c->channelId=p.value("channelId").toString();c->occurredAt=p.value("occurredAt").toString(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));c->preSeconds=p.value("preSeconds").toInt(15);c->postSeconds=p.value("postSeconds").toInt(30);c->sessionId=p.value("sessionId").toString();c->createdAt=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);if(c->evidenceId.isEmpty()||c->channelId.isEmpty()){error={"BAD_REQUEST","evidenceId and channelId required",false};return {};}
        if(c->sessionId.isEmpty()){QMutexLocker lock(&mutex_);for(auto& s:sessions_.values())if(s->channelId==c->channelId)c->sessionId=s->id;}
        {QMutexLocker lock(&mutex_);clips_[c->id]=c;}c->worker=std::thread(&MediaService::runClip,this,c);return QJsonObject{{"taskId",c->id},{"status","QUEUED"}};
    }
    if(method=="media.clip_status"){QMutexLocker lock(&mutex_);auto c=clips_.value(p.value("taskId").toString());if(!c){error={"NOT_FOUND","clip task not found",false};return {};}QJsonObject out{{"taskId",c->id},{"evidenceId",c->evidenceId},{"status",c->status},{"lastError",c->lastError}};if(!c->result.isEmpty())for(auto it=c->result.begin();it!=c->result.end();++it)out[it.key()]=it.value();return out;}
    if(method=="media.evidence_open"){
        QString terr;QByteArray plain=unprotect(p.value("ticket").toString(),&terr);if(plain.isEmpty()){error={"FORBIDDEN",terr,false};return {};}QJsonObject claim=QJsonDocument::fromJson(plain).object();if(claim.value("module").toString()!="fg-media"||claim.value("expiresAt").toInteger()<QDateTime::currentSecsSinceEpoch()){error={"FORBIDDEN","ticket expired or invalid",false};return {};}QString key=claim.value("objectKey").toString();if(key.contains("..")||key.startsWith('/')||key.startsWith('\\')){error={"BAD_REQUEST","invalid evidence key",false};return {};}QFile f(dataDir_+"/"+key);if(!f.open(QIODevice::ReadOnly)){error={"NOT_FOUND","evidence file not found",false};return {};}binary=f.readAll();f.close();return QJsonObject{{"evidenceId",claim.value("evidenceId").toString()},{"binaryLength",binary.size()},{"contentType","video/mp4"}};
    }
    error={"BAD_REQUEST","unknown media method",false};return {};
}






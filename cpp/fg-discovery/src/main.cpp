#include "fg_discovery.h"
#include "peer_identity.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QUuid>
#include <QUrl>
#include <QUdpSocket>
#include <QXmlStreamReader>
#include <QElapsedTimer>
#include <QFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTimer>
#include <QRegularExpression>
#include <QVector>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <fcntl.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <sys/stat.h>
#include <unistd.h>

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

static QByteArray protectTicket(const QByteArray& plain,QString* error=nullptr){
    const QByteArray key=ticketMasterKey(error);if(key.size()!=32)return {};
    QByteArray nonce(12,Qt::Uninitialized);if(RAND_bytes(reinterpret_cast<unsigned char*>(nonce.data()),nonce.size())!=1){if(error)*error="nonce generation failed";return {};}
    EVP_CIPHER_CTX* ctx=EVP_CIPHER_CTX_new();if(!ctx){if(error)*error="cipher init failed";return {};}
    QByteArray cipher(plain.size()+16,Qt::Uninitialized);int first=0,last=0;bool ok=EVP_EncryptInit_ex(ctx,EVP_aes_256_gcm(),nullptr,nullptr,nullptr)==1
        && EVP_CIPHER_CTX_ctrl(ctx,EVP_CTRL_GCM_SET_IVLEN,nonce.size(),nullptr)==1
        && EVP_EncryptInit_ex(ctx,nullptr,nullptr,reinterpret_cast<const unsigned char*>(key.constData()),reinterpret_cast<const unsigned char*>(nonce.constData()))==1
        && EVP_EncryptUpdate(ctx,reinterpret_cast<unsigned char*>(cipher.data()),&first,reinterpret_cast<const unsigned char*>(plain.constData()),plain.size())==1
        && EVP_EncryptFinal_ex(ctx,reinterpret_cast<unsigned char*>(cipher.data())+first,&last)==1;
    QByteArray tag(16,Qt::Uninitialized);ok=ok&&EVP_CIPHER_CTX_ctrl(ctx,EVP_CTRL_GCM_GET_TAG,tag.size(),tag.data())==1;EVP_CIPHER_CTX_free(ctx);
    if(!ok){if(error)*error="ticket encryption failed";return {};}
    cipher.resize(first+last);return QByteArray("FGT1",4)+nonce+tag+cipher;
}

static QString sourceFor(const QString& channel){
    if(channel=="ch-1")return "rtsp://127.0.0.1:8554/ch1";if(channel=="ch-2")return "rtsp://127.0.0.1:8554/ch2";
    if(channel=="ch-3")return "rtsp://127.0.0.1:8554/ch3";if(channel=="ch-4")return "rtsp://127.0.0.1:8554/ch4";return {};
}
static QString sourceForRef(const QString& ref){
    if(ref=="simulator:ch1")return "rtsp://127.0.0.1:8554/ch1";
    if(ref=="simulator:ch2")return "rtsp://127.0.0.1:8554/ch2";
    if(ref=="simulator:ch3")return "rtsp://127.0.0.1:8554/ch3";
    if(ref=="simulator:ch4")return "rtsp://127.0.0.1:8554/ch4";
    return {};
}
static QString scopeValue(const QString& scopes,const QString& marker){
    for(const QString& raw:scopes.split(' ',Qt::SkipEmptyParts)){
        const int pos=raw.indexOf(marker);
        if(pos>=0)return QUrl::fromPercentEncoding(raw.mid(pos+marker.size()).toUtf8());
    }
    return {};
}
static QJsonArray simulatedDevices(){
    QJsonArray devices;
    for(int index=1;index<=4;++index){
        const QString channel=QStringLiteral("ch%1").arg(index);
        const QString sourceRef=QStringLiteral("simulator:%1").arg(channel);
        const QString name=QStringLiteral("FactoryGuard Simulator %1").arg(index,2,10,QLatin1Char('0'));
        const QString endpoint=QStringLiteral("urn:uuid:factoryguard-sim-%1").arg(index,2,10,QLatin1Char('0'));
        const QString xaddr=QStringLiteral("http://127.0.0.1:%1/onvif/device_service").arg(8080+index);
        QJsonArray channels;
        channels.append(QJsonObject{{"code",channel},{"name",name+" main"}});
        devices.append(QJsonObject{
            {"externalId",endpoint},{"name",name},{"protocol","ONVIF"},
            {"manufacturer","FactoryGuard"},{"model","FG-SIM-720P"},
            {"address","127.0.0.1"},{"port",8080+index},{"xaddr",xaddr},
            {"sourceRef",sourceRef},{"channels",channels},{"available",true}
        });
    }
    return devices;
}
static QJsonArray discoverDevices();
static QJsonArray simulatedSourceCandidates(){
    QJsonArray candidates;
    const QJsonArray cameras=simulatedDevices();
    for(const auto& value:cameras){
        QJsonObject item=value.toObject();
        const QString externalId=item.value("externalId").toString();
        item["candidateId"]="candidate-"+externalId.section(':',-1);
        item["stableIdentity"]="onvif:"+externalId;
        item["sourceKind"]="camera";
        item["suggestedSourceType"]="camera";
        item["suggestedSourceTypeVersion"]=1;
        item["suggestedName"]=item.value("name").toString();
        item["capabilities"]=QJsonArray{"heartbeat","status","event"};
        item["renameable"]=true;
        candidates.append(item);
    }
    candidates.append(QJsonObject{
        {"candidateId","candidate-sim-water-01"},{"stableIdentity","simulated:water-sensor-01"},
        {"sourceKind","sensor"},{"protocol","SIMULATED"},{"name","模拟水位传感器 01"},
        {"suggestedName","模拟水位传感器 01"},{"suggestedSourceType","water_level"},
        {"suggestedSourceTypeVersion",1},{"capabilities",QJsonArray{"telemetry","heartbeat","alarm"}},
        {"manufacturer","FactoryGuard"},{"model","FG-SIM-WATER"},{"address","127.0.0.1"},
        {"available",true},{"renameable",true}
    });
    candidates.append(QJsonObject{
        {"candidateId","candidate-sim-fire-01"},{"stableIdentity","simulated:fire-panel-01"},
        {"sourceKind","sensor"},{"protocol","SIMULATED"},{"name","模拟消防主机 01"},
        {"suggestedName","模拟消防主机 01"},{"suggestedSourceType","fire_alarm"},
        {"suggestedSourceTypeVersion",1},{"capabilities",QJsonArray{"event","heartbeat","status","alarm"}},
        {"manufacturer","FactoryGuard"},{"model","FG-SIM-FIRE"},{"address","127.0.0.1"},
        {"available",true},{"renameable",true}
    });
    return candidates;
}
static QJsonArray cameraSourceCandidates(){
    QJsonArray candidates;
    for(const auto& value:discoverDevices()){
        QJsonObject item=value.toObject();
        const QString externalId=item.value("externalId").toString();
        item["candidateId"]="candidate-"+externalId.section(':',-1);
        item["stableIdentity"]="onvif:"+externalId;
        item["sourceKind"]="camera";
        item["suggestedSourceType"]="camera";
        item["suggestedSourceTypeVersion"]=1;
        item["suggestedName"]=item.value("name").toString();
        item["capabilities"]=QJsonArray{"heartbeat","status","event"};
        item["renameable"]=true;
        candidates.append(item);
    }
    return candidates;
}
static QJsonArray discoverDevices(){
    QUdpSocket socket;
    if(!socket.bind(QHostAddress::AnyIPv4,0,QUdpSocket::ShareAddress)){
        return {};
    }
    socket.setSocketOption(QAbstractSocket::MulticastTtlOption,1);
    const QByteArray probe=R"XML(<?xml version="1.0" encoding="UTF-8"?>
<e:Envelope xmlns:e="http://www.w3.org/2003/05/soap-envelope" xmlns:w="http://schemas.xmlsoap.org/ws/2004/08/addressing" xmlns:d="http://schemas.xmlsoap.org/ws/2005/04/discovery" xmlns:dn="http://www.onvif.org/ver10/network/wsdl">
<e:Header><w:MessageID>uuid:factoryguard-discovery</w:MessageID><w:To e:mustUnderstand="true">urn:schemas-xmlsoap-org:ws:2005:04:discovery</w:To><w:Action e:mustUnderstand="true">http://schemas.xmlsoap.org/ws/2005/04/discovery/Probe</w:Action></e:Header>
<e:Body><d:Probe><d:Types>dn:NetworkVideoTransmitter</d:Types></d:Probe></e:Body></e:Envelope>)XML";
    socket.writeDatagram(probe,QHostAddress::LocalHost,3702);
    socket.writeDatagram(probe,QHostAddress(QStringLiteral("239.255.255.250")),3702);
    QMap<QString,QJsonObject> found;
    QElapsedTimer timer; timer.start();
    while(timer.elapsed()<1800){
        if(!socket.waitForReadyRead(80))continue;
        while(socket.hasPendingDatagrams()){
            QByteArray datagram;
            datagram.resize(static_cast<int>(socket.pendingDatagramSize()));
            socket.readDatagram(datagram.data(),datagram.size());
            QXmlStreamReader xml(datagram);
            QString endpoint,scopes,xaddrs;
            while(!xml.atEnd()){
                xml.readNext();
                if(!xml.isStartElement())continue;
                const QString tag=xml.name().toString();
                if(tag=="Address"&&endpoint.isEmpty())endpoint=xml.readElementText();
                else if(tag=="Scopes"&&scopes.isEmpty())scopes=xml.readElementText();
                else if(tag=="XAddrs"&&xaddrs.isEmpty())xaddrs=xml.readElementText();
            }
            const QString firstAddress=xaddrs.split(' ',Qt::SkipEmptyParts).value(0);
            if(endpoint.isEmpty()||firstAddress.isEmpty()||found.contains(endpoint))continue;
            const QUrl xaddr(firstAddress);
            QString name=scopeValue(scopes,"/name/");
            if(name.isEmpty())name="ONVIF 设备 "+xaddr.host();
            const QString sourceRef=scopeValue(scopes,"/FactoryGuard/source/");
            QJsonArray channels;
            channels.append(QJsonObject{{"code","main"},{"name",name+" 主码流"}});
            found.insert(endpoint,QJsonObject{
                {"externalId",endpoint},{"name",name},{"protocol","ONVIF"},
                {"manufacturer",scopeValue(scopes,"/manufacturer/")},
                {"model",scopeValue(scopes,"/model/")},
                {"address",xaddr.host()},{"port",xaddr.port(80)},{"xaddr",firstAddress},
                {"sourceRef",sourceRef},{"channels",channels},{"available",true}
            });
        }
    }
    if(found.isEmpty() && qEnvironmentVariable("FG_DISCOVERY_SIMULATOR_FALLBACK") == "1"){
        return simulatedDevices();
    }
    QJsonArray devices;
    for(const auto& device:found)devices.append(device);
    return devices;
}
static bool adapterSensitiveKey(const QString& key){
    static const QRegularExpression pattern(QStringLiteral("(?i)(secret|password|passwd|token|credential|cipher|api.?key|authorization|signature|private.?key)"));
    return pattern.match(key).hasMatch();
}
static bool adapterContainsSensitive(const QJsonValue& value,int depth=0){
    if(depth>6)return true;
    if(value.isObject()){
        const QJsonObject object=value.toObject();
        for(auto it=object.begin();it!=object.end();++it){
            if(adapterSensitiveKey(it.key())||adapterContainsSensitive(it.value(),depth+1))return true;
        }
    }else if(value.isArray()){
        for(const QJsonValue& item:value.toArray())if(adapterContainsSensitive(item,depth+1))return true;
    }
    return false;
}
static bool adapterNonEmpty(const QJsonObject& config,const QString& key){
    return config.value(key).isString()&&!config.value(key).toString().trimmed().isEmpty();
}
static bool adapterPositiveNumber(const QJsonObject& config,const QString& key){
    return config.value(key).isDouble()&&config.value(key).toDouble()>0;
}
static QJsonArray connectorAdapterList(){
    return QJsonArray{
        QJsonObject{{"connectorId","onvif"},{"protocol","onvif"},{"displayName","ONVIF 视频设备"},{"runtimeKind","adapter"},{"capabilities",QJsonArray{"discover","probe","video","heartbeat","status"}},{"legacyCompatibility",true}},
        QJsonObject{{"connectorId","rtsp"},{"protocol","rtsp"},{"displayName","RTSP 视频流"},{"runtimeKind","adapter"},{"capabilities",QJsonArray{"probe","video","heartbeat","status"}},{"legacyCompatibility",true}},
        QJsonObject{{"connectorId","modbus_tcp"},{"protocol","modbus_tcp"},{"displayName","Modbus TCP"},{"runtimeKind","adapter"},{"capabilities",QJsonArray{"discover","probe","telemetry","heartbeat","status"}}},
        QJsonObject{{"connectorId","opcua"},{"protocol","opcua"},{"displayName","OPC UA"},{"runtimeKind","adapter"},{"capabilities",QJsonArray{"discover","probe","telemetry","heartbeat","status"}}},
        QJsonObject{{"connectorId","mqtt"},{"protocol","mqtt"},{"displayName","MQTT"},{"runtimeKind","adapter"},{"capabilities",QJsonArray{"probe","telemetry","heartbeat","status"}}},
        QJsonObject{{"connectorId","bacnet_ip"},{"protocol","bacnet_ip"},{"displayName","BACnet/IP"},{"runtimeKind","adapter"},{"capabilities",QJsonArray{"discover","probe","telemetry","heartbeat","status"}}},
        QJsonObject{{"connectorId","iec104"},{"protocol","iec104"},{"displayName","IEC 60870-5-104"},{"runtimeKind","adapter"},{"capabilities",QJsonArray{"probe","telemetry","heartbeat","status"}}},
        QJsonObject{{"connectorId","profinet"},{"protocol","profinet"},{"displayName","PROFINET"},{"runtimeKind","adapter"},{"capabilities",QJsonArray{"discover","probe","telemetry","heartbeat","status"}}},
        QJsonObject{{"connectorId","external_adapter"},{"protocol","external_adapter"},{"displayName","标准 Ingress 外部适配器"},{"runtimeKind","external"},{"capabilities",QJsonArray{"probe","telemetry","event","heartbeat","status"}},{"requiresExternalAdapter",true}}
    };
}
static bool validateAdapterConfig(const QString& connectorId,const QJsonObject& config,QString& message){
    if(connectorId=="onvif"){
        if(!adapterNonEmpty(config,"endpoint")&&!adapterNonEmpty(config,"xaddr")&&!adapterNonEmpty(config,"address")){message="onvif requires endpoint, xaddr or address";return false;}
    }else if(connectorId=="rtsp"){
        if(!adapterNonEmpty(config,"sourceRef")){message="rtsp requires sourceRef";return false;}
    }else if(connectorId=="modbus_tcp"){
        if(!adapterNonEmpty(config,"host")||!adapterPositiveNumber(config,"port")||!adapterPositiveNumber(config,"unitId")){message="modbus_tcp requires host, port and unitId";return false;}
    }else if(connectorId=="opcua"){
        if(!adapterNonEmpty(config,"endpointUrl")||!adapterNonEmpty(config,"securityPolicy")){message="opcua requires endpointUrl and securityPolicy";return false;}
    }else if(connectorId=="mqtt"){
        if(!adapterNonEmpty(config,"brokerUrl")||!adapterNonEmpty(config,"topic")){message="mqtt requires brokerUrl and topic";return false;}
    }else if(connectorId=="bacnet_ip"){
        if(!adapterNonEmpty(config,"host")||!adapterPositiveNumber(config,"port")||!adapterPositiveNumber(config,"deviceInstance")){message="bacnet_ip requires host, port and deviceInstance";return false;}
    }else if(connectorId=="iec104"){
        if(!adapterNonEmpty(config,"host")||!adapterPositiveNumber(config,"port")||!adapterPositiveNumber(config,"commonAddress")){message="iec104 requires host, port and commonAddress";return false;}
    }else if(connectorId=="profinet"){
        if(!adapterNonEmpty(config,"interface")||!adapterNonEmpty(config,"stationName")){message="profinet requires interface and stationName";return false;}
    }else if(connectorId=="external_adapter"){
        if(!adapterNonEmpty(config,"adapterId")){message="external_adapter requires adapterId";return false;}
    }else{
        message="connector adapter is not registered";return false;
    }
    return true;
}
static QJsonObject probeConnectorAdapter(const QJsonObject& p,QJsonObject& error){
    const QString connectorId=p.value("connectorId").toString(p.value("protocol").toString()).trimmed().toLower();
    if(connectorId.isEmpty()){
        error=QJsonObject{{"code","BAD_REQUEST"},{"message","connectorId is required"},{"retryable",false}};return {};
    }
    bool found=false;
    for(const QJsonValue& value:connectorAdapterList()){
        if(value.toObject().value("connectorId").toString()==connectorId){found=true;break;}
    }
    if(!found){
        error=QJsonObject{{"code","NOT_FOUND"},{"message","connector adapter not registered"},{"retryable",false}};return {};
    }
    const QJsonObject config=p.value("config").toObject();
    if(adapterContainsSensitive(config)){
        error=QJsonObject{{"code","VALIDATION_FAILED"},{"message","connector probe config must not contain credentials or secrets"},{"retryable",false}};return {};
    }
    const bool hasConfig=!config.isEmpty();
    QString validationError;
    if(hasConfig&&!validateAdapterConfig(connectorId,config,validationError)){
        error=QJsonObject{{"code","VALIDATION_FAILED"},{"message",validationError},{"retryable",false}};return {};
    }
    const bool external=connectorId==QStringLiteral("external_adapter");
    return QJsonObject{
        {"connectorId",connectorId},
        {"declared",true},
        {"probeSupported",true},
        {"probeMode",hasConfig?"ADAPTER_CONTRACT":"DECLARATION_ONLY"},
        {"status",external?"ADAPTER_READY":"CONTRACT_READY"},
        {"requiresExternalAdapter",external},
        {"reachability","NOT_ATTEMPTED"},
        {"validatedConfig",hasConfig},
        {"configKeys",QJsonArray::fromStringList(config.keys())},
        {"observedAt",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}
    };
}
static QJsonObject doctor(){
    return QJsonObject{{"module","fg-discovery"},{"version","0.1.0"},{"pid",static_cast<double>(QCoreApplication::applicationPid())},{"status","READY"},
        {"started_at",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"checks",QJsonArray{QJsonObject{{"name","ticket_crypto"},{"status","OK"},{"message",""}},QJsonObject{{"name","adapter_registry"},{"status","OK"},{"message","protocol-neutral connector gateway"}},QJsonObject{{"name","legacy_onvif_adapter"},{"status","OK"},{"message","compatibility adapter"}}}},
        {"dependencies",QJsonArray()},{"last_error",QJsonValue(QJsonValue::Null)},
        {"capabilities",QJsonArray{"source.discover","source.discovery.candidates","device.discover","device.media_ticket","event.candidate","device.health","connector.adapter.list","connector.probe","connector.discover"}},
        {"metrics",QJsonObject{{"configuredChannels",4},{"activeSessions",0}}}};
}
static QJsonObject handle(const QString& method,const QJsonObject& p,QJsonObject& error){
    if(method=="connector.adapter.list"){
        return QJsonObject{{"adapters",connectorAdapterList()},{"protocolNeutral",true},{"observedAt",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
    }
    if(method=="connector.probe"){
        return probeConnectorAdapter(p,error);
    }
    if(method=="connector.discover"){
        const QString connectorId=p.value("connectorId").toString(p.value("protocol").toString()).trimmed().toLower();
        if(connectorId.isEmpty()||connectorId==QStringLiteral("onvif")){
            QElapsedTimer timer;timer.start();const QJsonArray devices=discoverDevices();
            return QJsonObject{{"sources",devices},{"devices",devices},{"protocol","onvif"},{"adapter","onvif"},{"durationMs",timer.elapsed()},{"discoveredAt",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
        }
        bool known=false;
        for(const QJsonValue& value:connectorAdapterList())if(value.toObject().value("connectorId").toString()==connectorId){known=true;break;}
        if(!known){error=QJsonObject{{"code","NOT_FOUND"},{"message","connector adapter not registered"},{"retryable",false}};return {};}
        return QJsonObject{{"sources",QJsonArray()},{"devices",QJsonArray()},{"protocol",connectorId},{"adapter",connectorId},{"durationMs",0},{"discoveredAt",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},{"note","adapter discovery is delegated to the registered adapter"}};
    }
    if(method=="source.discover"||method=="source.discovery.candidates"){
        QElapsedTimer timer;timer.start();
        QJsonArray sources=cameraSourceCandidates();
        if(qEnvironmentVariable("FG_DISCOVERY_SIMULATOR_FALLBACK")=="1"){
            sources=simulatedSourceCandidates();
        }
        return QJsonObject{{"sources",sources},{"protocol","MULTI"},{"durationMs",timer.elapsed()},
            {"discoveredAt",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
            {"adapterRegistry",QJsonArray{"onvif","rtsp","modbus_tcp","opcua","mqtt","bacnet_ip","iec104","profinet","external_adapter"}}};
    }
    if(method=="device.discover"){
        QElapsedTimer timer;timer.start();const QJsonArray devices=discoverDevices();
        return QJsonObject{{"devices",devices},{"protocol","ONVIF"},{"durationMs",timer.elapsed()},{"discoveredAt",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
    }
    if(method=="device.media_ticket"){
        const QString ch=p.value("channelId").toString(),sourceRef=p.value("sourceRef").toString();const QString src=sourceRef.isEmpty()?sourceFor(ch):sourceForRef(sourceRef);if(src.isEmpty()){error=QJsonObject{{"code","NOT_FOUND"},{"message","channel source not found"},{"retryable",false}};return {};}
        QJsonObject claim{{"module","fg-media"},{"channelId",ch},{"sourceRef",sourceRef},{"sourceUrl",src},{"action",p.value("action").toString("preview")},{"nonce",QUuid::createUuid().toString(QUuid::WithoutBraces)},{"expiresAt",QDateTime::currentDateTimeUtc().addSecs(300).toSecsSinceEpoch()}};
        QString derr;QByteArray cipher=protectTicket(QJsonDocument(claim).toJson(QJsonDocument::Compact),&derr);if(cipher.isEmpty()){error=QJsonObject{{"code","INTERNAL"},{"message",derr},{"retryable",false}};return {};}
        return QJsonObject{{"ticket",QString::fromLatin1(cipher.toBase64())},{"channelId",ch},{"expiresInSeconds",300}};
    }
    if(method=="event.candidate"){
        const QString ch=p.value("channelId").toString(),sourceRef=p.value("sourceRef").toString();if((sourceRef.isEmpty()?sourceFor(ch):sourceForRef(sourceRef)).isEmpty()){error=QJsonObject{{"code","NOT_FOUND"},{"message","channel source not found"},{"retryable",false}};return {};}
        const QString eventId=QUuid::createUuid().toString(QUuid::WithoutBraces),ts=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        return QJsonObject{{"eventId",eventId},{"channelId",ch},{"eventType",p.value("eventType").toString("intrusion")},{"severity",p.value("severity").toString("high")},{"sourceType",p.value("sourceType").toString("rtsp")},{"sourceId","fg-discovery-simulator"},{"sourceOccurredAt",ts},{"effectiveEventTime",ts},{"rawCode",p.value("rawCode").toString("SIM-INTRUSION")},{"dedupKey",p.value("dedupKey").toString(QString("device:%1:%2:%3").arg(ch,p.value("eventType").toString("intrusion"),ts))}};
    }
    if(method=="event.ingest_external"||method=="device.control")return QJsonObject{{"accepted",true},{"channelId",p.value("channelId").toString()},{"observedAt",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
    if(method=="device.health"||method=="source.health"){
        const QString site=p.value("siteId").toString("site-demo");
        QJsonArray data;for(int i=1;i<=4;++i)data.append(QJsonObject{{"channelId",QString("ch-%1").arg(i)},{"status","ONLINE"},{"siteId",site},{"simulated",true}});
        return QJsonObject{{"observedAt",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},{"data",data}};
    }
    error=QJsonObject{{"code","BAD_REQUEST"},{"message","unknown method"},{"retryable",false}};return {};
}
static QString localServerName(const QString& module) {
    QString directory = qEnvironmentVariable("FG_IPC_DIR");
    if (directory.isEmpty()) {
        const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
        directory = runtime.isEmpty() ? QDir::tempPath() + QString("/factoryguard-%1").arg(getuid()) : runtime + "/factoryguard";
    }
    QDir().mkpath(directory);
    QFile::setPermissions(directory, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    return QDir(directory).filePath("factoryguard-" + module + ".sock");
}

static QByteArray framed(const QByteArray& payload, quint8 frameType = 0x01) {
    const quint32 length = static_cast<quint32>(payload.size());
    QByteArray out(8, Qt::Uninitialized);
    out[0] = static_cast<char>(frameType);
    out[1] = '\0';
    out[2] = '\0';
    out[3] = '\0';
    for (int i = 0; i < 4; ++i) out[4 + i] = static_cast<char>((length >> (8 * i)) & 0xff);
    return out + payload;
}

static void sendPeerForbidden(QLocalSocket* socket) {
    const QJsonObject error{{"code", "FORBIDDEN"},
                            {"message", "peer executable is not permitted"},
                            {"retryable", false}, {"details", QJsonObject{}}};
    const QJsonObject response{{"jsonrpc", "2.0"}, {"id", QJsonValue(QJsonValue::Null)},
                               {"result", QJsonValue(QJsonValue::Null)}, {"error", error}};
    socket->write(framed(QJsonDocument(response).toJson(QJsonDocument::Compact)));
    socket->flush();
    socket->waitForBytesWritten(1000);
    socket->disconnectFromServer();
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (app.arguments().contains("--selftest")) {
        QString error;
        const QByteArray ticket = protectTicket("selftest", &error);
        if (ticket.isEmpty()) return 1;
        QJsonObject adapterError;
        const QJsonObject adapters = handle("connector.adapter.list", {}, adapterError);
        if (!adapterError.isEmpty() || adapters.value("adapters").toArray().size() < 9) return 1;
        const QJsonObject probe = handle("connector.probe",
            QJsonObject{{"connectorId", "modbus_tcp"},
                        {"config", QJsonObject{{"host", "127.0.0.1"}, {"port", 502}, {"unitId", 1}}}},
            adapterError);
        if (!adapterError.isEmpty() || probe.value("status").toString() != "CONTRACT_READY") return 1;
        const QJsonObject rejected = handle("connector.probe",
            QJsonObject{{"connectorId", "modbus_tcp"},
                        {"config", QJsonObject{{"host", "127.0.0.1"}, {"port", 502}, {"unitId", 1}, {"password", "x"}}}},
            adapterError);
        Q_UNUSED(rejected);
        return adapterError.value("code").toString() == "VALIDATION_FAILED" ? 0 : 1;
    }
    const QString serverName = localServerName("discovery");
    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server.listen(serverName)) {
        QLocalServer::removeServer(serverName);
        if (!server.listen(serverName)) return 2;
    }
    QFile::setPermissions(serverName, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    fprintf(stderr, "fg-discovery ready\n");

    QObject::connect(&server, &QLocalServer::newConnection, &server, [&] {
        while (QLocalSocket* socket = server.nextPendingConnection()) {
            PeerIdentity peer;
            QString peerError;
            if (!readPeerIdentity(socket->socketDescriptor(),
                                  {QStringLiteral("fg-core"),
                                   QStringLiteral("fg-agent"),
                                   QStringLiteral("factoryguard-supervisor")},
                                  peer, &peerError)) {
                sendPeerForbidden(socket);
                socket->deleteLater();
                continue;
            }
            auto* buffer = new QByteArray;
            QObject::connect(socket, &QLocalSocket::readyRead, socket,
                             [&, socket, buffer, peer] {
                buffer->append(socket->readAll());
                if (buffer->size() < 8) return;
                const quint8 frameType = static_cast<quint8>((*buffer)[0]);
                const quint8 flags = static_cast<quint8>((*buffer)[1]);
                const quint16 reserved = static_cast<quint8>((*buffer)[2])
                    | (static_cast<quint16>(static_cast<quint8>((*buffer)[3])) << 8);
                const quint32 length = static_cast<quint32>(static_cast<quint8>((*buffer)[4]))
                    | (static_cast<quint32>(static_cast<quint8>((*buffer)[5])) << 8)
                    | (static_cast<quint32>(static_cast<quint8>((*buffer)[6])) << 16)
                    | (static_cast<quint32>(static_cast<quint8>((*buffer)[7])) << 24);
                const auto sendError = [&](const QString& message) {
                    const QJsonObject error{{"code", "BAD_REQUEST"}, {"message", message}, {"retryable", false}};
                    const QJsonObject response{{"jsonrpc", "2.0"}, {"id", QJsonValue(QJsonValue::Null)},
                                               {"result", QJsonValue(QJsonValue::Null)}, {"error", error}};
                    socket->write(framed(QJsonDocument(response).toJson(QJsonDocument::Compact)));
                    socket->flush();
                    socket->waitForBytesWritten(1000);
                    socket->disconnectFromServer();
                };
                if (frameType != 0x01 || flags != 0 || reserved != 0) {
                    buffer->clear();
                    sendError("invalid IPC v2 JSON frame header");
                    return;
                }
                if (length == 0 || length > 1024 * 1024) {
                    buffer->clear();
                    sendError("invalid IPC v2 JSON frame size");
                    return;
                }
                if (buffer->size() < static_cast<qsizetype>(8 + length)) return;
                const QJsonDocument doc = QJsonDocument::fromJson(buffer->mid(8, length));
                buffer->remove(0, static_cast<qsizetype>(8 + length));
                QJsonValue id(QJsonValue::Null);
                QJsonObject result, error;
                bool stopping = false;
                if (!doc.isObject()) {
                    error = QJsonObject{{"code", "BAD_REQUEST"}, {"message", "invalid JSON"}, {"retryable", false}};
                } else {
                    const QJsonObject request = doc.object();
                    id = request.value("id");
                    const QString method = request.value("method").toString();
                    const bool lifecycle = method == "ping" || method == "version.get"
                        || method == "doctor.get";
                    if (peer.module == "factoryguard-supervisor" && lifecycle) {
                        if (method == "ping") result = QJsonObject{{"pong", true}};
                        else if (method == "version.get") result = QJsonObject{{"module", "fg-discovery"}, {"version", "0.1.0"}};
                        else result = doctor();
                    } else if (peer.module == "factoryguard-supervisor" && method == "shutdown") {
                        result = QJsonObject{{"stopping", true}};
                        stopping = true;
                    } else if (peer.module == "fg-core") {
                        if (lifecycle) {
                            if (method == "ping") result = QJsonObject{{"pong", true}};
                            else if (method == "version.get") result = QJsonObject{{"module", "fg-discovery"}, {"version", "0.1.0"}};
                            else result = doctor();
                        } else if (method != "shutdown") {
                            result = handle(method, request.value("params").toObject(), error);
                        } else {
                            error = QJsonObject{{"code", "FORBIDDEN"}, {"message", "shutdown is restricted to the supervisor"}, {"retryable", false}};
                        }
                    } else if (peer.module == "fg-agent") {
                        const bool allowed = method == "source.discover" || method == "source.discovery.candidates"
                            || method == "device.discover" || method == "device.health" || method == "source.health"
                            || method == "connector.adapter.list" || method == "connector.probe" || method == "connector.discover";
                        if (lifecycle) {
                            if (method == "ping") result = QJsonObject{{"pong", true}};
                            else if (method == "version.get") result = QJsonObject{{"module", "fg-discovery"}, {"version", "0.1.0"}};
                            else result = doctor();
                        } else if (allowed) {
                            result = handle(method, request.value("params").toObject(), error);
                        } else {
                            error = QJsonObject{{"code", "FORBIDDEN"}, {"message", "method is not permitted for fg-agent"}, {"retryable", false}};
                        }
                    } else {
                        error = QJsonObject{{"code", "FORBIDDEN"}, {"message", "method is not permitted for this peer"}, {"retryable", false}};
                    }
                }
                QJsonObject response{{"jsonrpc", "2.0"}, {"id", id}, {"result", error.isEmpty() ? QJsonValue(result) : QJsonValue(QJsonValue::Null)},
                                     {"error", error.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(error)}};
                socket->write(framed(QJsonDocument(response).toJson(QJsonDocument::Compact)));
                socket->flush();
                socket->waitForBytesWritten(1000);
                socket->disconnectFromServer();
                if (stopping) QTimer::singleShot(0, &app, &QCoreApplication::quit);
            });
            QObject::connect(socket, &QLocalSocket::disconnected, socket, [socket, buffer] {
                delete buffer;
                socket->deleteLater();
            });
        }
    });
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &app, [&] {
        server.close();
        QLocalServer::removeServer(serverName);
    });
    return app.exec();
}

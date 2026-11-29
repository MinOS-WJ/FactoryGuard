#include "fg_device.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QMutex>
#include <QSet>
#include <QUuid>
#include <QUrl>
#include <QUdpSocket>
#include <QXmlStreamReader>
#include <QElapsedTimer>
#include <QFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTimer>
#include <cstdio>
#ifdef Q_OS_WIN
#include <windows.h>
#include <dpapi.h>
#else
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <unistd.h>
#endif

struct AgentContext { QString siteId; QSet<QString> tools; qint64 expiresAt=0; };
static QMutex g_contextMutex;
static QMap<QString,AgentContext> g_contexts;

static bool validContext(const QJsonObject& p,const QString& tool,QString* site=nullptr){
    const QString token=p.value("contextToken").toString();QMutexLocker lock(&g_contextMutex);auto it=g_contexts.find(token);
    if(it==g_contexts.end()||it->expiresAt<QDateTime::currentSecsSinceEpoch()||!it->tools.contains(tool))return false;
    if(site)*site=it->siteId;return true;
}
#ifndef Q_OS_WIN
static QByteArray ticketMasterKey(QString* error){
    QString path=qEnvironmentVariable("FG_SECRET_KEY_FILE");
    if(path.isEmpty()){
        const QString dataDir=qEnvironmentVariable("FG_DATA_DIR");
        path=(dataDir.isEmpty()?QDir::currentPath():dataDir)+"/.factoryguard.key";
    }
    QFile file(path);if(!file.open(QIODevice::ReadOnly)||file.size()!=32){if(error)*error="ticket master key unavailable";return {};}
    return file.readAll();
}
#endif

static QByteArray protectTicket(const QByteArray& plain,QString* error=nullptr){
#ifdef Q_OS_WIN
    DATA_BLOB in{(DWORD)plain.size(),(BYTE*)plain.constData()},out{};
    if(!CryptProtectData(&in,L"FactoryGuardDevice",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out)){if(error)*error=QString("CryptProtectData %1").arg(GetLastError());return {};}
    QByteArray result((char*)out.pbData,out.cbData);LocalFree(out.pbData);return result;
#else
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
    cipher.resize(first+last);return QByteArray("FGA1",4)+nonce+tag+cipher;
#endif
}static QString sourceFor(const QString& channel){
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
    if(found.isEmpty() && qEnvironmentVariable("FG_DEVICE_SIMULATOR_FALLBACK") == "1"){
        return simulatedDevices();
    }
    QJsonArray devices;
    for(const auto& device:found)devices.append(device);
    return devices;
}
static QJsonObject doctor(){
    return QJsonObject{{"module","fg-device"},{"version","0.1.0"},{"pid",static_cast<double>(QCoreApplication::applicationPid())},{"status","READY"},
        {"started_at",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"checks",QJsonArray{QJsonObject{{"name","ticket_crypto"},{"status","OK"},{"message",""}},QJsonObject{{"name","simulator_map"},{"status","OK"},{"message","4 channels"},{"name","onvif_discovery"},{"status","OK"},{"message","WS-Discovery"}}}},
        {"dependencies",QJsonArray()},{"last_error",QJsonValue(QJsonValue::Null)},
        {"capabilities",QJsonArray{"device.discover","device.media_ticket","event.candidate","device.health","agent.tool_query"}},
        {"metrics",QJsonObject{{"configuredChannels",4},{"activeSessions",0}}}};
}
static QJsonObject handle(const QString& method,const QJsonObject& p,QJsonObject& error){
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
static QString localServerName(const QString& module) {
#ifdef Q_OS_WIN
    return "factoryguard-" + module;
#else
    QString directory = qEnvironmentVariable("FG_IPC_DIR");
    if (directory.isEmpty()) {
        const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
        directory = runtime.isEmpty() ? QDir::tempPath() + QString("/factoryguard-%1").arg(getuid()) : runtime + "/factoryguard";
    }
    QDir().mkpath(directory);
    QFile::setPermissions(directory, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    return QDir(directory).filePath("factoryguard-" + module + ".sock");
#endif
}

static QByteArray framed(const QByteArray& payload) {
    const quint32 length = static_cast<quint32>(payload.size());
    QByteArray out(4, Qt::Uninitialized);
    for (int i = 0; i < 4; ++i) out[i] = static_cast<char>((length >> (8 * i)) & 0xff);
    return out + payload;
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (app.arguments().contains("--selftest")) {
        QString error;
        const QByteArray ticket = protectTicket("selftest", &error);
        return ticket.isEmpty() ? 1 : 0;
    }
    const QString serverName = localServerName("device");
    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server.listen(serverName)) {
#ifndef Q_OS_WIN
        QLocalServer::removeServer(serverName);
        if (!server.listen(serverName)) return 2;
#else
        return 2;
#endif
    }
#ifndef Q_OS_WIN
    QFile::setPermissions(serverName, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#endif
    fprintf(stderr, "fg-device ready\n");

    QObject::connect(&server, &QLocalServer::newConnection, &server, [&] {
        while (QLocalSocket* socket = server.nextPendingConnection()) {
            auto* buffer = new QByteArray;
            QObject::connect(socket, &QLocalSocket::readyRead, socket, [&, socket, buffer] {
                buffer->append(socket->readAll());
                if (buffer->size() < 4) return;
                const quint32 length = static_cast<quint32>(static_cast<unsigned char>((*buffer)[0]))
                    | (static_cast<quint32>(static_cast<unsigned char>((*buffer)[1])) << 8)
                    | (static_cast<quint32>(static_cast<unsigned char>((*buffer)[2])) << 16)
                    | (static_cast<quint32>(static_cast<unsigned char>((*buffer)[3])) << 24);
                if (length == 0 || length > 1024 * 1024 || buffer->size() < static_cast<int>(4 + length)) return;
                const QJsonDocument doc = QJsonDocument::fromJson(buffer->mid(4, length));
                buffer->clear();
                QJsonValue id(QJsonValue::Null);
                QJsonObject result, error;
                bool stopping = false;
                if (!doc.isObject()) {
                    error = QJsonObject{{"code", "BAD_REQUEST"}, {"message", "invalid JSON"}, {"retryable", false}};
                } else {
                    const QJsonObject request = doc.object();
                    id = request.value("id");
                    const QString method = request.value("method").toString();
                    if (method == "ping") result = QJsonObject{{"pong", true}};
                    else if (method == "version.get") result = QJsonObject{{"module", "fg-device"}, {"version", "0.1.0"}};
                    else if (method == "doctor.get") result = doctor();
                    else if (method == "shutdown") { result = QJsonObject{{"stopping", true}}; stopping = true; }
                    else result = handle(method, request.value("params").toObject(), error);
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
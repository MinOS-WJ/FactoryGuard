#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>
#include <QtGlobal>

class QHttpServerRequest;
class QHttpServerResponse;

namespace factoryguard::core {

// A small response-header container shared by Qt 6.4 (Ubuntu 24.04/Debian 12)
// and newer Qt releases, where QHttpServer switched from mutable header lists
// to QHttpHeaders.  Product code only needs the operations below.
class HttpHeaders final {
public:
    enum class WellKnownHeader {
        AcceptRanges,
        CacheControl,
        ContentDisposition,
        ContentLength,
        ContentRange,
        ContentType,
        Cookie,
        Host,
        Range,
        SetCookie,
        XContentTypeOptions,
        XFrameOptions,
    };

    using Entry = QPair<QByteArray, QByteArray>;

    HttpHeaders() = default;

    bool append(WellKnownHeader name, const QByteArray& value) {
        return append(headerName(name), value);
    }
    bool append(const QByteArray& name, const QByteArray& value) {
        if (name.isEmpty()) return false;
        entries_.append({name, value});
        return true;
    }

    bool replaceOrAppend(WellKnownHeader name, const QByteArray& value) {
        return replaceOrAppend(headerName(name), value);
    }
    bool replaceOrAppend(const QByteArray& name, const QByteArray& value) {
        if (name.isEmpty()) return false;
        for (Entry& entry : entries_) {
            if (entry.first.compare(name, Qt::CaseInsensitive) == 0) {
                entry.second = value;
                return true;
            }
        }
        entries_.append({name, value});
        return true;
    }

    QByteArray value(WellKnownHeader name) const { return value(headerName(name)); }
    QByteArray value(const QByteArray& name) const {
        for (const Entry& entry : entries_) {
            if (entry.first.compare(name, Qt::CaseInsensitive) == 0) return entry.second;
        }
        return {};
    }

    QList<QByteArray> values(WellKnownHeader name) const { return values(headerName(name)); }
    QList<QByteArray> values(const QByteArray& name) const {
        QList<QByteArray> result;
        for (const Entry& entry : entries_) {
            if (entry.first.compare(name, Qt::CaseInsensitive) == 0) result.append(entry.second);
        }
        return result;
    }

    const QList<Entry>& entries() const { return entries_; }

    static QByteArray headerName(WellKnownHeader name) {
        switch (name) {
        case WellKnownHeader::AcceptRanges: return "Accept-Ranges";
        case WellKnownHeader::CacheControl: return "Cache-Control";
        case WellKnownHeader::ContentDisposition: return "Content-Disposition";
        case WellKnownHeader::ContentLength: return "Content-Length";
        case WellKnownHeader::ContentRange: return "Content-Range";
        case WellKnownHeader::ContentType: return "Content-Type";
        case WellKnownHeader::Cookie: return "Cookie";
        case WellKnownHeader::Host: return "Host";
        case WellKnownHeader::Range: return "Range";
        case WellKnownHeader::SetCookie: return "Set-Cookie";
        case WellKnownHeader::XContentTypeOptions: return "X-Content-Type-Options";
        case WellKnownHeader::XFrameOptions: return "X-Frame-Options";
        }
        return {};
    }

private:
    QList<Entry> entries_;
};

QByteArray requestHeader(const QHttpServerRequest& request, const QByteArray& name);
QByteArray requestHeader(const QHttpServerRequest& request, HttpHeaders::WellKnownHeader name);
void setResponseHeaders(QHttpServerResponse& response, const HttpHeaders& headers);
void setResponseHeader(QHttpServerResponse& response, const QByteArray& name,
                       const QByteArray& value);
void addResponseHeader(QHttpServerResponse& response, const QByteArray& name,
                       const QByteArray& value);

} // namespace factoryguard::core

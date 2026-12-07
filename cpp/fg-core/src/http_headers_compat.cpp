#include "http_headers_compat.h"

#include <QHttpServerRequest>
#include <QHttpServerResponse>

#if __has_include(<QHttpHeaders>)
#include <QHttpHeaders>
#define FG_QT_HAS_HTTP_HEADERS 1
#endif

namespace factoryguard::core {

QByteArray requestHeader(const QHttpServerRequest& request, const QByteArray& name) {
#if defined(FG_QT_HAS_HTTP_HEADERS)
    if (name.compare("Content-Type", Qt::CaseInsensitive) == 0) {
        const QByteArray contentType =
            request.headers().value(QHttpHeaders::WellKnownHeader::ContentType).toByteArray();
        return contentType.isEmpty() ? request.value(name) : contentType;
    }
    const QByteArray value = request.headers().value(name).toByteArray();
    return value.isEmpty() ? request.value(name) : value;
#else
    return request.value(name);
#endif
}

QByteArray requestHeader(const QHttpServerRequest& request, HttpHeaders::WellKnownHeader name) {
    return requestHeader(request, HttpHeaders::headerName(name));
}

void setResponseHeaders(QHttpServerResponse& response, const HttpHeaders& headers) {
#if defined(FG_QT_HAS_HTTP_HEADERS)
    QHttpHeaders qtHeaders;
    for (const auto& [name, value] : headers.entries()) qtHeaders.append(name, value);
    response.setHeaders(std::move(qtHeaders));
#else
    response.clearHeaders();
    for (const auto& [name, value] : headers.entries()) response.addHeader(name, value);
#endif
}

void setResponseHeader(QHttpServerResponse& response, const QByteArray& name,
                       const QByteArray& value) {
#if defined(FG_QT_HAS_HTTP_HEADERS)
    QHttpHeaders headers = response.headers();
    headers.replaceOrAppend(name, value);
    response.setHeaders(std::move(headers));
#else
    response.setHeader(name, value);
#endif
}

void addResponseHeader(QHttpServerResponse& response, const QByteArray& name,
                       const QByteArray& value) {
#if defined(FG_QT_HAS_HTTP_HEADERS)
    QHttpHeaders headers = response.headers();
    headers.append(name, value);
    response.setHeaders(std::move(headers));
#else
    response.addHeader(name, value);
#endif
}

} // namespace factoryguard::core

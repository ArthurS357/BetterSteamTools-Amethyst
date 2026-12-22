#include "include/Http.h"

#include "include/Encoding.h"
#include "include/HttpLogic.h"
#include "include/Log.h"
#include "include/Numbers.h"

#include <windows.h>
#include <winhttp.h>

#include <chrono>
#include <format>
#include <mutex>
#include <string>

// Present since the Windows 8.1 SDK; define defensively so an older SDK header
// still compiles (the option is simply a no-op on pre-8.1 runtimes).
#ifndef WINHTTP_OPTION_DECOMPRESSION
#define WINHTTP_OPTION_DECOMPRESSION 118
#endif
#ifndef WINHTTP_DECOMPRESSION_FLAG_ALL
#define WINHTTP_DECOMPRESSION_FLAG_GZIP    0x00000001
#define WINHTTP_DECOMPRESSION_FLAG_DEFLATE 0x00000002
#define WINHTTP_DECOMPRESSION_FLAG_ALL \
    (WINHTTP_DECOMPRESSION_FLAG_GZIP | WINHTTP_DECOMPRESSION_FLAG_DEFLATE)
#endif

namespace OSTPlatform::Http {
namespace {

std::mutex g_userAgentMutex;
std::wstring g_userAgent = kDefaultUserAgent;

struct ParsedUrl {
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTP_PORT;
    bool tls = false;
    bool valid = false;
};

ParsedUrl ParseUrl(const char* rawUrl) {
    ParsedUrl out;
    if (!rawUrl) return out;

    std::string url(rawUrl);
    if (url.starts_with("https://")) {
        out.tls = true;
        out.port = INTERNET_DEFAULT_HTTPS_PORT;
        url = url.substr(8);
    } else if (url.starts_with("http://")) {
        url = url.substr(7);
    } else {
        return out;
    }

    const size_t slash = url.find('/');
    const std::string hostPart = url.substr(0, slash);
    out.path = (slash != std::string::npos)
        ? L"/" + std::wstring(url.begin() + slash + 1, url.end())
        : L"/";

    const size_t colon = hostPart.find(':');
    if (colon != std::string::npos) {
        out.host = std::wstring(hostPart.begin(), hostPart.begin() + colon);
        const auto port = Numbers::ParseUInt32(hostPart, {colon + 1});
        if (!port || *port == 0 || *port > 65535) return out;
        out.port = static_cast<INTERNET_PORT>(*port);
    } else {
        out.host = std::wstring(hostPart.begin(), hostPart.end());
    }

    out.valid = !out.host.empty();
    return out;
}

} // namespace

void SetUserAgent(const wchar_t* userAgent) {
    std::lock_guard<std::mutex> lock(g_userAgentMutex);
    g_userAgent = (userAgent && userAgent[0]) ? userAgent : kDefaultUserAgent;
}

std::wstring ActiveUserAgent() {
    std::lock_guard<std::mutex> lock(g_userAgentMutex);
    return g_userAgent;
}

Result Execute(const wchar_t* method,
               const char* url,
               const void* reqBody,
               uint32_t reqBodyLen,
               const wchar_t* headers,
               uint32_t timeoutResolve,
               uint32_t timeoutConnect,
               uint32_t timeoutSend,
               uint32_t timeoutRecv,
               uint32_t maxBodyBytes) {
    Result r;

    ParsedUrl pu = ParseUrl(url);
    if (!pu.valid) {
        OSTP_LOG_WARN("Invalid URL: {}", Logic::LogUrl(url ? url : ""));
        return r;
    }

    auto t0 = std::chrono::steady_clock::now();

    const std::wstring userAgent = ActiveUserAgent();
    HINTERNET hSession = WinHttpOpen(userAgent.c_str(),
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!hSession) {
        OSTP_LOG_WARN("{} - WinHttpOpen failed (error={})", Logic::LogUrl(url), GetLastError());
        return r;
    }

    WinHttpSetTimeouts(hSession, timeoutResolve, timeoutConnect, timeoutSend, timeoutRecv);

    // Ask for and transparently decode gzip/deflate. Best-effort: pre-Win8.1
    // WinHTTP does not support this option and simply serves uncompressed.
    {
        DWORD decompress = WINHTTP_DECOMPRESSION_FLAG_ALL;
        WinHttpSetOption(hSession, WINHTTP_OPTION_DECOMPRESSION,
                         &decompress, sizeof(decompress));
    }

    HINTERNET hConnect = WinHttpConnect(hSession, pu.host.c_str(), pu.port, 0);
    if (!hConnect) {
        OSTP_LOG_WARN("{} - WinHttpConnect(host='{}', port={}) failed (error={})",
                      Logic::LogUrl(url),
                      Encoding::WideToUtf8(pu.host),
                      pu.port,
                      GetLastError());
        WinHttpCloseHandle(hSession);
        return r;
    }

    const DWORD flags = pu.tls ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect,
        method,
        pu.path.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        flags);
    if (!hRequest) {
        OSTP_LOG_WARN("{} - WinHttpOpenRequest failed (error={})", Logic::LogUrl(url), GetLastError());
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return r;
    }

    if (headers && headers[0]) {
        if (!WinHttpAddRequestHeaders(
            hRequest,
            headers,
            static_cast<DWORD>(wcslen(headers)),
            WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
            OSTP_LOG_WARN("{} - WinHttpAddRequestHeaders failed (error={})", Logic::LogUrl(url), GetLastError());
        }
    }

    const DWORD totalLen = reqBodyLen;
    if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
            const_cast<void*>(reqBody), reqBodyLen, totalLen, 0)) {
        OSTP_LOG_WARN("{} - WinHttpSendRequest failed (error={})", Logic::LogUrl(url), GetLastError());
    } else if (!WinHttpReceiveResponse(hRequest, nullptr)) {
        OSTP_LOG_WARN("{} - WinHttpReceiveResponse failed (error={})", Logic::LogUrl(url), GetLastError());
    } else {
        DWORD sz = sizeof(r.status);
        if (!WinHttpQueryHeaders(
            hRequest,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &r.status,
            &sz,
            WINHTTP_NO_HEADER_INDEX)) {
            OSTP_LOG_WARN("{} - WinHttpQueryHeaders(status) failed (error={})", Logic::LogUrl(url), GetLastError());
        }

        // v1.8.3: one allocation up front when the server announces the size; never past the
        // cap, so a lying Content-Length costs no more than a real body could.
        DWORD contentLength = 0;
        DWORD clSize = sizeof(contentLength);
        if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &contentLength, &clSize,
                                WINHTTP_NO_HEADER_INDEX)) {
            r.body.reserve((std::min)(static_cast<size_t>(contentLength), static_cast<size_t>(maxBodyBytes)));
        }

        // Any way to stop before the body is whole (it outgrew maxBodyBytes, the read took
        // longer than TotalReadBudget, or a read failed) leaves ok false (v1.8.2):
        // a cut body must not pass for a complete one.
        bool truncated = false;
        const auto readBudget = Logic::TotalReadBudget(timeoutRecv, maxBodyBytes);
        const auto readStart = std::chrono::steady_clock::now();
        DWORD avail = 0;
        while (true) {
            if (Logic::DeadlinePassed(readStart, std::chrono::steady_clock::now(), readBudget)) {
                OSTP_LOG_WARN("{} - reading the body took more than {}ms, giving up",
                              Logic::LogUrl(url), readBudget.count());
                truncated = true;
                break;
            }
            if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
                OSTP_LOG_WARN("{} - WinHttpQueryDataAvailable failed (error={})", Logic::LogUrl(url), GetLastError());
                truncated = true;
                break;
            }
            if (!avail) break;

            const size_t off = r.body.size();
            const size_t want = Logic::NextReadSize(avail, off, maxBodyBytes);
            r.body.resize(off + want);
            DWORD read = 0;
            if (!WinHttpReadData(hRequest, r.body.data() + off, static_cast<DWORD>(want), &read)) {
                OSTP_LOG_WARN("{} - WinHttpReadData(size={}) failed (error={})",
                              Logic::LogUrl(url), want, GetLastError());
                r.body.resize(off);
                truncated = true;
                break;
            }
            r.body.resize(off + read);
            if (Logic::ExceededCap(r.body.size(), maxBodyBytes)) {
                OSTP_LOG_WARN("{} - body is larger than the {}-byte limit, discarding the rest",
                              Logic::LogUrl(url), maxBodyBytes);
                r.body.resize(maxBodyBytes);
                truncated = true;
                break;
            }
        }

        if (r.status < 200 || r.status >= 300) {
            // Never the body: it can hold tickets, manifest codes or an echoed secret.
            OSTP_LOG_WARN("{} - unexpected HTTP {}  body_bytes={}",
                             Logic::LogUrl(url),
                             r.status,
                             r.body.size());
        }
        r.ok = !truncated;
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    OSTP_LOG_DEBUG("{} - elapsed: {}ms status={} body_bytes={}",
                   Logic::LogUrl(url), elapsed, r.status, r.body.size());

    return r;
}

} // namespace OSTPlatform::Http

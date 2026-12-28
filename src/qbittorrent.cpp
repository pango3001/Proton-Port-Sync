#include "qbittorrent.h"

#include <windows.h>
#include <winhttp.h>

#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <string>

#pragma comment(lib, "winhttp.lib")

namespace {

std::wstring widen(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &out[0], len);
    return out;
}

std::string narrow(const wchar_t* s, int len) {
    if (len <= 0) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, s, len, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, len, &out[0], n, nullptr, nullptr);
    return out;
}

std::string urlEncode(const std::string& s) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                                c == '.' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

std::string winhttpErrorText(DWORD code) {
    switch (code) {
        case ERROR_WINHTTP_CANNOT_CONNECT:
            return "cannot connect (is qBittorrent running with the WebUI enabled?)";
        case ERROR_WINHTTP_TIMEOUT:
            return "request timed out";
        case ERROR_WINHTTP_NAME_NOT_RESOLVED:
            return "host name not resolved";
        case ERROR_WINHTTP_CONNECTION_ERROR:
            return "connection error";
        case ERROR_WINHTTP_SECURE_FAILURE:
            return "TLS failure";
        default:
            return "WinHTTP error " + std::to_string(code);
    }
}

// Pulls the value of the first Set-Cookie header ("SID=abc123; path=/...").
std::string extractCookie(HINTERNET request) {
    DWORD size = 0;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_SET_COOKIE, WINHTTP_HEADER_NAME_BY_INDEX,
                        WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) return std::string();

    std::wstring buf(size / sizeof(wchar_t) + 1, L'\0');
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_SET_COOKIE, WINHTTP_HEADER_NAME_BY_INDEX,
                             &buf[0], &size, WINHTTP_NO_HEADER_INDEX)) {
        return std::string();
    }
    buf.resize(wcslen(buf.c_str()));

    const std::string header = narrow(buf.c_str(), static_cast<int>(buf.size()));
    const size_t semi = header.find(';');
    return (semi == std::string::npos) ? header : header.substr(0, semi);
}

// Finds "listen_port": N in the preferences JSON.
bool parseListenPort(const std::string& json, uint16_t& port) {
    const std::string key = "\"listen_port\"";
    size_t pos = json.find(key);
    if (pos == std::string::npos) return false;
    pos += key.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    if (pos >= json.size() || json[pos] != ':') return false;
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;

    unsigned long value = 0;
    bool anyDigit = false;
    while (pos < json.size() && json[pos] >= '0' && json[pos] <= '9') {
        value = value * 10 + static_cast<unsigned long>(json[pos] - '0');
        anyDigit = true;
        ++pos;
        if (value > 65535) return false;
    }
    if (!anyDigit) return false;
    port = static_cast<uint16_t>(value);
    return true;
}

}  // namespace

QBittorrentClient::QBittorrentClient(std::string baseUrl, std::string username, std::string password)
    : baseUrl_(std::move(baseUrl)), username_(std::move(username)), password_(std::move(password)) {
    // Normalise the base URL: strip a trailing slash.
    while (!baseUrl_.empty() && baseUrl_.back() == '/') baseUrl_.pop_back();
}

QBittorrentClient::~QBittorrentClient() {
    if (session_) {
        WinHttpCloseHandle(static_cast<HINTERNET>(session_));
        session_ = nullptr;
    }
}

bool QBittorrentClient::init(std::string& error) {
    // Parse "http://host:port".
    std::string rest = baseUrl_;
    const std::string scheme = "http://";
    if (rest.compare(0, scheme.size(), scheme) != 0) {
        error = "qbit_url must start with http:// (got: " + baseUrl_ + ")";
        return false;
    }
    rest = rest.substr(scheme.size());
    const size_t slash = rest.find('/');
    if (slash != std::string::npos) rest = rest.substr(0, slash);

    uint16_t port = 8080;
    const size_t colon = rest.rfind(':');
    std::string host = rest;
    if (colon != std::string::npos) {
        host = rest.substr(0, colon);
        const std::string portStr = rest.substr(colon + 1);
        if (portStr.empty()) {
            error = "qbit_url has an empty port";
            return false;
        }
        const unsigned long parsed = std::strtoul(portStr.c_str(), nullptr, 10);
        if (parsed == 0 || parsed > 65535) {
            error = "qbit_url has an invalid port: " + portStr;
            return false;
        }
        port = static_cast<uint16_t>(parsed);
    }
    if (host.empty()) {
        error = "qbit_url has no host";
        return false;
    }

    host_ = widen(host);
    port_ = port;

    HINTERNET session = WinHttpOpen(L"proton-port-sync/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        error = "WinHttpOpen failed: " + winhttpErrorText(GetLastError());
        return false;
    }
    session_ = session;
    return true;
}

bool QBittorrentClient::request(const wchar_t* verb,
                                const wchar_t* path,
                                const std::string& body,
                                bool sendCookie,
                                std::string& response,
                                std::string& error) {
    response.clear();
    if (!session_) {
        error = "client not initialised";
        return false;
    }

    HINTERNET conn = WinHttpConnect(static_cast<HINTERNET>(session_), host_.c_str(), port_, 0);
    if (!conn) {
        error = "WinHttpConnect failed: " + winhttpErrorText(GetLastError());
        return false;
    }

    HINTERNET req = WinHttpOpenRequest(conn, verb, path, nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (!req) {
        error = "WinHttpOpenRequest failed: " + winhttpErrorText(GetLastError());
        WinHttpCloseHandle(conn);
        return false;
    }

    // Cookies are handled by hand so we can reuse the SID from the login reply.
    DWORD disableCookies = WINHTTP_DISABLE_COOKIES;
    WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &disableCookies, sizeof(disableCookies));

    // qBittorrent rejects API calls without a Referer header (CSRF protection).
    std::wstring headers = L"Referer: " + widen(baseUrl_) + L"/\r\n";
    if (!body.empty()) {
        headers += L"Content-Type: application/x-www-form-urlencoded\r\n";
    }
    if (sendCookie && !cookie_.empty()) {
        headers += L"Cookie: " + widen(cookie_) + L"\r\n";
    }
    WinHttpAddRequestHeaders(req, headers.c_str(), static_cast<DWORD>(-1),
                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

    const DWORD bodyLen = static_cast<DWORD>(body.size());
    const BOOL sent = WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                        body.empty() ? WINHTTP_NO_REQUEST_DATA
                                                     : const_cast<char*>(body.data()),
                                        bodyLen, bodyLen, 0);
    if (!sent) {
        error = "WinHttpSendRequest failed: " + winhttpErrorText(GetLastError());
        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        return false;
    }
    if (!WinHttpReceiveResponse(req, nullptr)) {
        error = "WinHttpReceiveResponse failed: " + winhttpErrorText(GetLastError());
        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        return false;
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);

    // Capture a rotated session cookie if one is being handed out.
    const std::string freshCookie = extractCookie(req);
    if (!freshCookie.empty()) cookie_ = freshCookie;

    std::string text;
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(req, &available)) break;
        if (available == 0) break;
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(req, &chunk[0], available, &read) || read == 0) break;
        chunk.resize(read);
        text += chunk;
    }

    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);

    if (status != 200) {
        if (status == 403) {
            error = "qBittorrent returned HTTP 403 (forbidden) - check qbit_user/qbit_pass, "
                    "or enable 'Bypass authentication for clients on localhost'";
        } else {
            error = "qBittorrent returned HTTP " + std::to_string(status);
        }
        return false;
    }

    response = text;
    return true;
}

bool QBittorrentClient::login(std::string& error) {
    if (username_.empty() && password_.empty()) return true;  // localhost auth bypass

    const std::string body = "username=" + urlEncode(username_) + "&password=" + urlEncode(password_);
    std::string response;
    if (!request(L"POST", L"/api/v2/auth/login", body, false, response, error)) return false;

    if (response.rfind("Ok.", 0) != 0) {
        error = "qBittorrent rejected the credentials (reply: '" + response.substr(0, 40) + "')";
        return false;
    }
    if (cookie_.empty()) {
        error = "login succeeded but no session cookie was returned";
        return false;
    }
    return true;
}

bool QBittorrentClient::getListenPort(uint16_t& port, std::string& error) {
    std::string response;
    if (!request(L"GET", L"/api/v2/app/preferences", std::string(), true, response, error)) {
        return false;
    }
    if (!parseListenPort(response, port)) {
        error = "could not find listen_port in the preferences response";
        return false;
    }
    return true;
}

bool QBittorrentClient::setListenPort(uint16_t port, std::string& error) {
    const std::string json = "{\"listen_port\":" + std::to_string(port) + "}";
    const std::string body = "json=" + urlEncode(json);
    std::string response;
    return request(L"POST", L"/api/v2/app/setPreferences", body, true, response, error);
}

#pragma once

#include <cstdint>
#include <string>

// Minimal qBittorrent WebUI API (v2) client: enough to log in and to read or
// change the torrent listen port. Talks to 127.0.0.1 over WinHTTP.
class QBittorrentClient {
public:
    QBittorrentClient(std::string baseUrl, std::string username, std::string password);
    ~QBittorrentClient();

    QBittorrentClient(const QBittorrentClient&) = delete;
    QBittorrentClient& operator=(const QBittorrentClient&) = delete;

    // Opens the WinHTTP session. Does not contact qBittorrent.
    bool init(std::string& error);

    // Logs in when credentials were supplied; no-op otherwise (for WebUI
    // installs with localhost auth bypass). Safe to call again after an
    // HTTP 403 to refresh the session cookie.
    bool login(std::string& error);

    bool getListenPort(uint16_t& port, std::string& error);
    bool setListenPort(uint16_t port, std::string& error);

private:
    bool request(const wchar_t* verb,
                 const wchar_t* path,
                 const std::string& body,
                 bool sendCookie,
                 std::string& response,
                 std::string& error);

    std::string baseUrl_;
    std::wstring host_;
    uint16_t port_ = 8080;
    std::string username_;
    std::string password_;
    std::string cookie_;
    void* session_ = nullptr;  // HINTERNET
};

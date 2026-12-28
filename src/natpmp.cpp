#include "natpmp.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <string>

#pragma comment(lib, "ws2_32.lib")

namespace {

bool g_wsaStarted = false;

uint32_t readU32(const unsigned char* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

void writeU32(unsigned char* p, uint32_t v) {
    p[0] = static_cast<unsigned char>((v >> 24) & 0xFF);
    p[1] = static_cast<unsigned char>((v >> 16) & 0xFF);
    p[2] = static_cast<unsigned char>((v >> 8) & 0xFF);
    p[3] = static_cast<unsigned char>(v & 0xFF);
}

std::string resultCodeText(uint16_t code) {
    switch (code) {
        case 0: return "success";
        case 1: return "unsupported version";
        case 2: return "not authorised (port forwarding disabled in ProtonVPN?)";
        case 3: return "network failure";
        case 4: return "out of resources";
        case 5: return "unsupported opcode";
        default: return "unknown result code";
    }
}

}  // namespace

bool natpmpInit(std::string& error) {
    if (g_wsaStarted) return true;
    WSADATA wsa{};
    const int rc = WSAStartup(MAKEWORD(2, 2), &wsa);
    if (rc != 0) {
        error = "WSAStartup failed (" + std::to_string(rc) + ")";
        return false;
    }
    g_wsaStarted = true;
    return true;
}

void natpmpShutdown() {
    if (g_wsaStarted) {
        WSACleanup();
        g_wsaStarted = false;
    }
}

NatPmpResult natpmpRequestMapping(const std::string& gateway,
                                  uint16_t internalPort,
                                  uint8_t protocol,
                                  uint32_t lifetimeSec,
                                  int timeoutMs) {
    NatPmpResult result;

    if (!g_wsaStarted) {
        result.error = "winsock not initialised";
        return result;
    }

    const SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        result.error = "socket() failed (" + std::to_string(WSAGetLastError()) + ")";
        return result;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(kNatPmpPort);
    addr.sin_addr.s_addr = 0;
    if (inet_pton(AF_INET, gateway.c_str(), &addr.sin_addr) != 1) {
        closesocket(sock);
        result.error = "invalid gateway address: " + gateway;
        return result;
    }

    // RFC 6886 request: version(1) opcode(1) reserved(2) internal port(2)
    // suggested external port(2) lifetime(4), all big endian.
    unsigned char request[12] = {0};
    request[0] = 0;  // version
    request[1] = protocol;
    request[4] = static_cast<unsigned char>(internalPort >> 8);
    request[5] = static_cast<unsigned char>(internalPort & 0xFF);
    // bytes 6-7 stay 0: let the gateway choose the external port
    writeU32(request + 8, lifetimeSec);

    // At most two attempts, each waiting half of the timeout.
    const int perAttemptMs = (timeoutMs > 1) ? (timeoutMs / 2) : timeoutMs;
    unsigned char reply[64];

    for (int attempt = 0; attempt < 2; ++attempt) {
        if (sendto(sock, reinterpret_cast<const char*>(request), sizeof(request), 0,
                   reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            result.error = "sendto() failed (" + std::to_string(WSAGetLastError()) + ")";
            closesocket(sock);
            return result;
        }

        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(sock, &readSet);
        timeval tv{};
        tv.tv_sec = perAttemptMs / 1000;
        tv.tv_usec = (perAttemptMs % 1000) * 1000;

        const int ready = select(0, &readSet, nullptr, nullptr, &tv);
        if (ready <= 0) continue;  // timed out (or select failed): retransmit

        int fromLen = static_cast<int>(sizeof(addr));
        const int n = recvfrom(sock, reinterpret_cast<char*>(reply), sizeof(reply), 0,
                              reinterpret_cast<sockaddr*>(&addr), &fromLen);
        if (n < 16) continue;

        if (reply[0] != 0 || reply[1] != static_cast<unsigned char>(protocol | 0x80)) {
            continue;  // not the reply we asked for
        }

        const uint16_t code = static_cast<uint16_t>((reply[2] << 8) | reply[3]);
        if (code != 0) {
            result.error = "gateway refused the mapping: " + resultCodeText(code) +
                           " (" + std::to_string(code) + ")";
            closesocket(sock);
            return result;
        }

        result.ok = true;
        result.externalPort = static_cast<uint16_t>((reply[10] << 8) | reply[11]);
        result.lifetime = readU32(reply + 12);
        closesocket(sock);
        return result;
    }

    result.error = "no NAT-PMP reply from " + gateway + " (VPN not connected?)";
    closesocket(sock);
    return result;
}

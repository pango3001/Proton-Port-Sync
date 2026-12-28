#pragma once

#include <cstdint>
#include <string>

// ProtonVPN exposes port forwarding through NAT-PMP on the tunnel gateway
// (10.2.0.1:5351 for WireGuard). The gateway hands out a random port per
// session with a short lease (~60s), so the port changes on every reconnect.

constexpr uint8_t kNatPmpProtoUdp = 1;
constexpr uint8_t kNatPmpProtoTcp = 2;
constexpr uint16_t kNatPmpPort = 5351;

struct NatPmpResult {
    bool ok = false;
    uint16_t externalPort = 0;  // port the gateway mapped for this session
    uint32_t lifetime = 0;      // lease length in seconds
    std::string error;          // human readable reason when ok == false
};

// One-time Winsock initialisation. Safe to call more than once.
bool natpmpInit(std::string& error);
void natpmpShutdown();

// Sends a mapping request for `protocol` (kNatPmpProtoUdp / kNatPmpProtoTcp)
// to gateway:5351. `suggestedPort` of 0 lets the gateway pick. `timeoutMs`
// bounds the whole exchange (including one retransmit).
NatPmpResult natpmpRequestMapping(const std::string& gateway,
                                  uint16_t internalPort,
                                  uint8_t protocol,
                                  uint32_t lifetimeSec,
                                  int timeoutMs);

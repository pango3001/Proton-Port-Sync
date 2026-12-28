// proton-port-sync
//
// Keeps qBittorrent's listen port in sync with the port ProtonVPN hands out
// through NAT-PMP. The gateway allocates a random port per VPN session, so
// every reconnect needs qBittorrent to be told the new one.

#include "natpmp.h"
#include "qbittorrent.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>

#ifndef PROJECT_VERSION
#define PROJECT_VERSION "0.0.0"
#endif

namespace {

struct Options {
    std::string qbitUrl = "http://127.0.0.1:8080";
    std::string qbitUser;
    std::string qbitPass;
    std::string gateway = "10.2.0.1";
    int intervalSec = 45;
    bool once = false;
    bool dryRun = false;
    bool verbose = false;
    bool probe = false;
    std::string configPath;  // empty -> <exe dir>\config.ini
    std::string logPath;     // empty -> <exe dir>\proton-port-sync.log
    bool noLog = false;

    // Which values were given on the command line (those win over config.ini).
    bool qbitUrlSet = false;
    bool qbitUserSet = false;
    bool qbitPassSet = false;
    bool gatewaySet = false;
    bool intervalSet = false;
    bool logPathSet = false;
};

volatile bool g_running = true;

BOOL WINAPI ctrlHandler(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT) {
        g_running = false;
        return TRUE;
    }
    return FALSE;
}

std::string exeDir() {
    char buf[MAX_PATH] = {0};
    const DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string path(buf, n);
    const size_t slash = path.find_last_of("\\/");
    return (slash == std::string::npos) ? std::string(".") : path.substr(0, slash);
}

std::string trim(const std::string& s) {
    const size_t first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return std::string();
    const size_t last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

std::string timestamp() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u:%02u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

// Timestamped log file with per-key de-duplication so a long VPN outage does
// not spam one line per poll interval.
class Logger {
public:
    bool echo = false;      // show lines on stdout as well
    bool quietWarnings = false;  // set in --once mode: only log actual changes

    void open(const std::string& path) {
        path_ = path;
        if (path_.empty()) return;
        // Rotate at ~512 KiB.
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (GetFileAttributesExA(path_.c_str(), GetFileExInfoStandard, &data)) {
            const ULONGLONG size = (static_cast<ULONGLONG>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
            if (size > 512u * 1024u) {
                const std::string old = path_ + ".old";
                MoveFileExA(path_.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
            }
        }
    }

    void info(const std::string& message) { write(message); }

    void change(const std::string& message) { write(message); }

    // Warn once per distinct message per key (and never in --once mode unless verbose).
    void warn(const std::string& key, const std::string& message) {
        if (quietWarnings) return;
        auto it = lastWarn_.find(key);
        if (it != lastWarn_.end() && it->second == message) return;
        lastWarn_[key] = message;
        write("warning: " + message);
    }

    // Forget the last warning for a key (a poll succeeded, so a future failure should be logged).
    void clearWarn(const std::string& key) { lastWarn_.erase(key); }

private:
    void write(const std::string& message) {
        const std::string line = timestamp() + "  " + message;
        if (echo) {
            std::fputs((line + "\n").c_str(), stdout);
            std::fflush(stdout);
        }
        if (path_.empty()) return;
        std::ofstream f(path_, std::ios::app);
        if (f) f << line << "\n";
    }

    std::string path_;
    std::map<std::string, std::string> lastWarn_;
};

void printUsage() {
    std::puts(
        "proton-port-sync " PROJECT_VERSION "\n"
        "\n"
        "Keeps qBittorrent's listen port in sync with ProtonVPN's NAT-PMP\n"
        "port-forwarding port, which changes on every VPN session.\n"
        "\n"
        "Usage: proton-port-sync [options]\n"
        "\n"
        "  --once              run a single sync tick and exit (for Task Scheduler)\n"
        "  --dry-run           report the port that would be set, change nothing\n"
        "  --probe             ask the VPN gateway for the port and exit (no qBittorrent contact)\n"
        "  --interval <sec>    seconds between polls in loop mode (default 45)\n"
        "  --qbit <url>        qBittorrent WebUI base URL (default http://127.0.0.1:8080)\n"
        "  --user <name>       WebUI username\n"
        "  --pass <password>   WebUI password\n"
        "  --gateway <ip>      ProtonVPN NAT-PMP gateway (default 10.2.0.1)\n"
        "  --config <path>     config file (default <exe dir>\\config.ini)\n"
        "  --log <path>        log file (default <exe dir>\\proton-port-sync.log)\n"
        "  --verbose           print every poll result, not just changes\n"
        "  --no-log            disable the log file\n"
        "  --version           print version and exit\n"
        "  --help              print this help and exit\n"
        "\n"
        "Exit codes (--once): 0 synced or changed, 1 error, 2 VPN/NAT-PMP unavailable,\n"
        "3 qBittorrent WebUI unavailable.\n");
}

// Fills in only the values that were not given on the command line.
bool loadConfigFile(const std::string& path, Options& opt, std::string& error) {
    std::ifstream f(path);
    if (!f) {
        error = "cannot open config file: " + path;
        return false;
    }
    std::string line;
    int lineNo = 0;
    while (std::getline(f, line)) {
        ++lineNo;
        const std::string trimmed = trim(line);
        if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#' || trimmed[0] == '[') continue;

        const size_t eq = trimmed.find('=');
        if (eq == std::string::npos) {
            error = "config line " + std::to_string(lineNo) + ": expected key=value";
            return false;
        }
        const std::string key = trim(trimmed.substr(0, eq));
        const std::string value = trim(trimmed.substr(eq + 1));

        if (key == "qbit_url") {
            if (!opt.qbitUrlSet) opt.qbitUrl = value;
        } else if (key == "qbit_user") {
            if (!opt.qbitUserSet) opt.qbitUser = value;
        } else if (key == "qbit_pass") {
            if (!opt.qbitPassSet) opt.qbitPass = value;
        } else if (key == "gateway") {
            if (!opt.gatewaySet) opt.gateway = value;
        } else if (key == "interval") {
            const int parsed = std::atoi(value.c_str());
            if (parsed < 1 || parsed > 3600) {
                error = "config line " + std::to_string(lineNo) + ": interval must be 1..3600";
                return false;
            }
            if (!opt.intervalSet) opt.intervalSec = parsed;
        } else {
            error = "config line " + std::to_string(lineNo) + ": unknown key '" + key + "'";
            return false;
        }
    }
    return true;
}

bool parseArgs(int argc, char** argv, Options& opt, bool& showHelp, bool& showVersion,
               std::string& error) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto needValue = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                error = std::string(name) + " requires a value";
                return nullptr;
            }
            return argv[++i];
        };

        if (arg == "--help" || arg == "-h") {
            showHelp = true;
        } else if (arg == "--version") {
            showVersion = true;
        } else if (arg == "--once") {
            opt.once = true;
        } else if (arg == "--dry-run") {
            opt.dryRun = true;
        } else if (arg == "--probe") {
            opt.probe = true;
        } else if (arg == "--verbose") {
            opt.verbose = true;
        } else if (arg == "--no-log") {
            opt.noLog = true;
        } else if (arg == "--interval") {
            const char* v = needValue("--interval");
            if (!v) return false;
            const int parsed = std::atoi(v);
            if (parsed < 1 || parsed > 3600) {
                error = "--interval must be 1..3600";
                return false;
            }
            opt.intervalSec = parsed;
            opt.intervalSet = true;
        } else if (arg == "--qbit" || arg == "--user" || arg == "--pass" ||
                   arg == "--gateway" || arg == "--config" || arg == "--log") {
            const char* v = needValue(arg.c_str());
            if (!v) return false;
            if (arg == "--qbit") {
                opt.qbitUrl = v;
                opt.qbitUrlSet = true;
            } else if (arg == "--user") {
                opt.qbitUser = v;
                opt.qbitUserSet = true;
            } else if (arg == "--pass") {
                opt.qbitPass = v;
                opt.qbitPassSet = true;
            } else if (arg == "--gateway") {
                opt.gateway = v;
                opt.gatewaySet = true;
            } else if (arg == "--config") {
                opt.configPath = v;
            } else if (arg == "--log") {
                opt.logPath = v;
                opt.logPathSet = true;
            }
        } else {
            error = "unknown option: " + arg;
            return false;
        }
    }
    return true;
}

enum class TickStatus { Synced, Changed, VpnUnavailable, QbitUnavailable };

struct TickOutcome {
    TickStatus status = TickStatus::Synced;
    uint16_t vpnPort = 0;
    uint16_t oldPort = 0;
    std::string error;
};

TickOutcome runTick(const Options& opt, QBittorrentClient& qbit, Logger& log) {
    TickOutcome out;

    // 1. Ask the VPN gateway which port this session should use. Both UDP and
    //    TCP mappings are requested: ProtonVPN expects both to be present, and
    //    sending them refreshes the short NAT-PMP lease.
    //
    //    The internal port must be a constant (0): Proton keys the mapping on
    //    it, so passing qBittorrent's current listen port here would hand back
    //    a different external port on every request and the port would churn
    //    forever.
    const std::string& gw = opt.gateway;
    uint16_t currentPort = 0;
    std::string qbitErr;
    if (qbit.getListenPort(currentPort, qbitErr)) {
        log.clearWarn("qbit");
    }

    const NatPmpResult udp = natpmpRequestMapping(gw, 0, kNatPmpProtoUdp, 60, 2000);
    if (!udp.ok) {
        out.status = TickStatus::VpnUnavailable;
        out.error = udp.error;
        log.warn("vpn", udp.error);
        return out;
    }
    log.clearWarn("vpn");

    const NatPmpResult tcp = natpmpRequestMapping(gw, 0, kNatPmpProtoTcp, 60, 2000);
    const uint16_t vpnPort = (udp.externalPort != 0) ? udp.externalPort : tcp.externalPort;
    if (vpnPort == 0) {
        out.status = TickStatus::VpnUnavailable;
        out.error = "gateway returned port 0";
        log.warn("vpn", out.error);
        return out;
    }
    if (!tcp.ok && opt.verbose) {
        log.info("note: TCP mapping request failed (" + tcp.error + "), UDP mapping is active");
    }
    out.vpnPort = vpnPort;

    // 2. Compare with what qBittorrent is using.
    if (currentPort == 0 && !qbit.getListenPort(currentPort, qbitErr)) {
        out.status = TickStatus::QbitUnavailable;
        out.error = qbitErr;
        log.warn("qbit", qbitErr);
        return out;
    }
    out.oldPort = currentPort;

    if (currentPort == vpnPort) {
        out.status = TickStatus::Synced;
        if (opt.verbose) {
            log.info("port " + std::to_string(vpnPort) + " unchanged");
        }
        return out;
    }

    // 3. Push the new port.
    if (opt.dryRun) {
        out.status = TickStatus::Changed;
        log.info("dry run: port " + std::to_string(currentPort) + " -> " +
                 std::to_string(vpnPort) + " (not applied)");
        return out;
    }

    std::string setErr;
    if (!qbit.setListenPort(vpnPort, setErr)) {
        // Session cookie may have expired; log in again and retry once.
        if (!qbit.login(setErr) || !qbit.setListenPort(vpnPort, setErr)) {
            out.status = TickStatus::QbitUnavailable;
            out.error = setErr;
            log.warn("qbit", setErr);
            return out;
        }
    }
    log.clearWarn("qbit");

    // Verify.
    uint16_t after = 0;
    std::string verifyErr;
    if (!qbit.getListenPort(after, verifyErr) || after != vpnPort) {
        out.status = TickStatus::QbitUnavailable;
        out.error = "port change to " + std::to_string(vpnPort) + " did not stick";
        log.warn("qbit", out.error);
        return out;
    }

    out.status = TickStatus::Changed;
    log.change("port " + std::to_string(currentPort) + " -> " + std::to_string(vpnPort));
    return out;
}

void sleepInterruptible(int seconds) {
    const int slices = seconds * 10;
    for (int i = 0; i < slices && g_running; ++i) {
        Sleep(100);
    }
}

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    bool showHelp = false;
    bool showVersion = false;
    std::string error;

    if (!parseArgs(argc, argv, opt, showHelp, showVersion, error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }
    if (showHelp) {
        printUsage();
        return 0;
    }
    if (showVersion) {
        std::printf("proton-port-sync %s\n", PROJECT_VERSION);
        return 0;
    }

    // Config file: explicit path, or <exe dir>\config.ini when it exists.
    // Missing implicit config is fine; everything then comes from flags/defaults.
    const std::string dir = exeDir();
    const bool explicitConfig = !opt.configPath.empty();
    if (!explicitConfig) opt.configPath = dir + "\\config.ini";
    {
        std::ifstream probe(opt.configPath);
        if (probe.good() || explicitConfig) {
            if (!loadConfigFile(opt.configPath, opt, error)) {
                std::fprintf(stderr, "error: %s\n", error.c_str());
                return 1;
            }
        }
    }

    if (opt.noLog) {
        opt.logPath.clear();
    } else if (opt.logPath.empty()) {
        opt.logPath = dir + "\\proton-port-sync.log";
    }

    Logger log;
    log.open(opt.logPath);
    log.echo = (GetConsoleWindow() != nullptr) || opt.once == false || opt.verbose;
    log.quietWarnings = opt.once && !opt.verbose;

    SetConsoleCtrlHandler(ctrlHandler, TRUE);

    if (!natpmpInit(error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }

    if (opt.probe) {
        const NatPmpResult udp = natpmpRequestMapping(opt.gateway, 0, kNatPmpProtoUdp, 60, 2000);
        if (!udp.ok) {
            std::fprintf(stderr, "probe failed: %s\n", udp.error.c_str());
            natpmpShutdown();
            return 2;
        }
        const NatPmpResult tcp = natpmpRequestMapping(opt.gateway, 0, kNatPmpProtoTcp, 60, 2000);
        std::printf("gateway %s\n  udp port: %u (lease %us)\n", opt.gateway.c_str(),
                    static_cast<unsigned>(udp.externalPort), static_cast<unsigned>(udp.lifetime));
        if (tcp.ok) {
            std::printf("  tcp port: %u (lease %us)\n", static_cast<unsigned>(tcp.externalPort),
                        static_cast<unsigned>(tcp.lifetime));
        } else {
            std::printf("  tcp request failed: %s\n", tcp.error.c_str());
        }
        natpmpShutdown();
        return 0;
    }

    QBittorrentClient qbit(opt.qbitUrl, opt.qbitUser, opt.qbitPass);
    if (!qbit.init(error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        natpmpShutdown();
        return 1;
    }

    // Login is only attempted when credentials exist; qBittorrent may also be
    // running with localhost auth bypass. A failure here is retried on each
    // tick, so qBittorrent being closed at startup is not fatal.
    bool loggedIn = false;
    if (!qbit.login(error)) {
        log.warn("login", error);
    } else {
        loggedIn = true;
    }

    if (opt.once) {
        const TickOutcome out = runTick(opt, qbit, log);
        if (out.status == TickStatus::VpnUnavailable || out.status == TickStatus::QbitUnavailable) {
            const std::string msg = "error: " + out.error;
            std::fprintf(stderr, "%s\n", msg.c_str());
            if (opt.verbose) log.info(msg);
            natpmpShutdown();
            return out.status == TickStatus::VpnUnavailable ? 2 : 3;
        }
        if (out.status == TickStatus::Synced && opt.verbose) {
            log.info("port " + std::to_string(out.vpnPort) + " already in sync");
        }
        natpmpShutdown();
        return 0;
    }

    log.info(std::string("starting (interval ") + std::to_string(opt.intervalSec) +
             "s, gateway " + opt.gateway + ", qbit " + opt.qbitUrl +
             (opt.dryRun ? ", dry run" : "") + ")");

    while (g_running) {
        if (!loggedIn && !(opt.qbitUser.empty() && opt.qbitPass.empty())) {
            std::string loginErr;
            if (qbit.login(loginErr)) {
                loggedIn = true;
                log.clearWarn("login");
            } else {
                log.warn("login", loginErr);
            }
        }

        const TickOutcome out = runTick(opt, qbit, log);
        if (out.status == TickStatus::QbitUnavailable && loggedIn) {
            // Cookie may have expired; the next tick re-authenticates.
            loggedIn = false;
        }

        sleepInterruptible(opt.intervalSec);
    }

    log.info("stopped");
    natpmpShutdown();
    return 0;
}

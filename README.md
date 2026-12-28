# proton-port-sync

[![build](https://github.com/pango3001/Proton-Port-Sync/actions/workflows/build.yml/badge.svg)](https://github.com/pango3001/Proton-Port-Sync/actions/workflows/build.yml)
[![release](https://img.shields.io/github/v/release/pango3001/Proton-Port-Sync)](https://github.com/pango3001/Proton-Port-Sync/releases/latest)
[![license](https://img.shields.io/github/license/pango3001/Proton-Port-Sync)](LICENSE)

Keeps qBittorrent's listen port in sync with the port ProtonVPN hands out through
NAT-PMP port forwarding.

## Why

ProtonVPN does not give you a fixed forwarded port. Port forwarding works over
NAT-PMP on the tunnel gateway (`10.2.0.1:5351` for WireGuard): the gateway picks
a random free port for the session, leases it for ~60 seconds, and hands back a
different one on every reconnect. There is no way to request a specific port.

qBittorrent, meanwhile, keeps whatever port is in its settings. So after each
VPN reconnect the client is announcing a port that is no longer forwarded, and
incoming peers stop reaching it.

`proton-port-sync` closes that gap: it asks the gateway for the current port and
pushes it into qBittorrent through the WebUI API whenever it differs.

## How it works

Each tick:

1. Send a NAT-PMP mapping request (UDP and TCP) to the gateway; the reply
   carries the mapped external port and the lease length. The request uses
   internal port `0` on purpose: ProtonVPN keys the mapping on the internal
   port, so passing qBittorrent's current listen port there makes the gateway
   hand out a fresh external port on every request.
2. Read qBittorrent's current `listen_port` via `GET /api/v2/app/preferences`.
3. If they differ, `POST /api/v2/app/setPreferences` with
   `json={"listen_port":<port>}`.

The port change is applied live by qBittorrent — no restart, no re-check, peers
stay connected; the new port is simply announced to trackers and the DHT from
then on.

Everything else is a quiet no-op: if the VPN is down the NAT-PMP request times
out, if qBittorrent is closed the WebUI call fails with "cannot connect". Both
are retried on the next tick and logged once, not once per poll.

## Requirements

- Windows 10/11, x64
- ProtonVPN with **Port forwarding** enabled in the app (paid feature)
- qBittorrent with the **WebUI enabled** and bound to the ProtonVPN interface
- Build only: CMake 3.16+ and MSVC (VS 2022). The resulting exe is statically
  linked (`/MT`) and has no runtime dependencies.

## Download

Grab `proton-port-sync.exe`, `run_hidden.vbs` and `config.ini` from the
[latest release](https://github.com/pango3001/Proton-Port-Sync/releases/latest),
put them in one folder, fill in `config.ini`, and schedule it as described under
[Running it](#running-it). The release `config.ini` is a copy of
`config.example.ini` with empty credentials.

## Build

```bat
build.bat
```

or manually:

```bat
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

Output: `build\Release\proton-port-sync.exe` (~300 KB).

## Configure

Copy `config.example.ini` to `config.ini` next to the exe and fill it in.
`config.ini` is gitignored — it holds your WebUI password in plain text.

```ini
qbit_url=http://127.0.0.1:8080
qbit_user=admin
qbit_pass=your-password
gateway=10.2.0.1
interval=45
```

Leave `qbit_user`/`qbit_pass` blank if you have enabled *Bypass authentication
for clients on localhost* in qBittorrent's WebUI settings.

Command line flags override the config file. `--help` lists all of them.

## Running it

### Option A — resident loop

```bat
proton-port-sync.exe --interval 45
```

Polls every 45 s (inside Proton's 60 s lease) until Ctrl+C. Stays idle when the
VPN or qBittorrent are down. Register at logon so it survives reboots:

```bat
schtasks /create /tn "ProtonPortSync" /sc onlogon /rl limited ^
  /tr "\"C:\Program Files\proton-port-sync\proton-port-sync.exe\""
```

### Option B — once-a-minute scheduled task (no resident process)

```bat
proton-port-sync.exe --once
```

Does one tick and exits. Schedule it every minute (via `run_hidden.vbs` so no
console window flashes):

```bat
schtasks /create /tn "ProtonPortSync" /sc minute /mo 1 /rl limited ^
  /tr "wscript.exe //B //Nologo C:\dev\Proton-Port-Sync\build\Release\run_hidden.vbs --once"
```

Trade-off: up to ~60 s of stale port after a reconnect instead of ~45 s, in
exchange for no always-running process.

Both options use the same binary and the same `config.ini`.

## Commands

| Flag | What it does |
|---|---|
| `--probe` | Ask the gateway for the port and print it. Touches nothing. |
| `--once` | Single tick, then exit (for Task Scheduler). |
| `--dry-run` | Report what would change, apply nothing. |
| `--verbose` | Print every poll, not just changes. |
| `--no-log` | Do not write the log file. |
| `--interval <sec>` | Poll interval in loop mode (default 45). |
| `--qbit <url>` `--user <name>` `--pass <pw>` | WebUI endpoint and credentials. |
| `--gateway <ip>` | NAT-PMP gateway (default `10.2.0.1`). |

Exit codes with `--once`: `0` in sync or changed, `1` error, `2` VPN/NAT-PMP
unavailable, `3` qBittorrent WebUI unavailable.

## Log

`proton-port-sync.log` next to the exe, rotated to `.old` at 512 KiB. Only state
changes are written:

```
2026-12-28 10:29:33  starting (interval 45s, gateway 10.2.0.1, qbit http://127.0.0.1:8080)
2026-12-28 10:31:02  port 47739 -> 58422
```

Warnings are de-duplicated per category ("vpn", "qbit", "login") so a long
outage does not fill the file. In `--once` mode warnings are not written at all
unless `--verbose` is passed.

## Troubleshooting

Run a tick in the foreground with everything visible:

```bat
proton-port-sync.exe --once --dry-run --verbose
```

- **`no NAT-PMP reply from 10.2.0.1`** — VPN is not connected, or port forwarding
  is disabled in the ProtonVPN app.
- **`gateway refused the mapping: not authorised`** — port forwarding is off for
  this session/server.
- **`HTTP 403 (forbidden)`** — wrong WebUI credentials, or localhost auth bypass
  is off and no credentials were supplied.
- **`cannot connect`** — qBittorrent is closed, or the WebUI is not enabled on
  the configured port.
- **`port change ... did not stick`** — usually the WebUI session cookie expired
  mid-tick; the client re-logs in and retries automatically, this should be
  transient.

## Notes / limitations

- Only qBittorrent is updated. Firewall rules, port forwards on your router, or
  anything else pointing at the old port are not touched — the port changes by
  design, so nothing downstream can rely on a fixed number.
- The script binds nothing and opens no inbound port; it only sends a UDP
  NAT-PMP request and talks to the local WebUI.
- `10.2.0.1` is the WireGuard gateway. OpenVPN tunnels use a different gateway
  address — override with `--gateway` / `gateway=`.

## License

MIT — see [LICENSE](LICENSE).

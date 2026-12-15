# Digital Voice Modem - FNE CLI/Web UI Management Platform

[![Python 3.8+](https://img.shields.io/badge/python-3.8+-blue.svg)](https://www.python.org/downloads/)

## Overview

Digital Voice Modem FNE CLI/Web UI Management Platform provides unified management tools for a DVM FNE with a Cisco IOS-like command-line interface, and a browser-based web UI.

**Be aware this project is a work in progress, and subject to change. No support is given for this project at this time.**

Run directly without pip install. See [Quick Start](#quick-start) below.

## Features

- **Cisco IOS-style CLI**: Familiar command structure with tab completion, command history, and hierarchical modes
- **Web UI**: Browser-based management interface built on FastAPI and HTMX with PAM authentication
- **Unified Operations**: Single codebase for all management operations
- **REST API Integration**: Direct communication with dvmhost/fne services
- **Radio Operations**: RID inhibit/uninhibit, paging, and status checks
- **Log Management**: System log viewing with filtering
- **Talkgroup Management**: System talkgroup configuration
- **FNE Health**: Shared CLI/dashboard health and alarm reporting
- **Network Topology**: Live peers, sites, grants, channels, and recent call activity
- **Call Records**: Read-only SQLite queries with filters and pagination
- **No Installation Required**: Run directly with `./run` or install as package

## Quick Start

```bash
cd dvm_mgmt

# Install dependencies (one-time)
./install.sh

# Run directly
./run            # Start the CLI
```

## Usage

### CLI Mode (Cisco IOS-style)

```bash
run --mode cli
```

Example commands:
```
dvmmgmt> enable
dvmmgmt# show logs system
dvmmgmt# show radio status
dvmmgmt# radio inhibit 1234567
dvmmgmt# reload service fne
```

### Web UI Mode

```bash
# Start on default port 8080, bound to all interfaces
run --mode web

# Custom host and port
run --mode web --web-host 127.0.0.1 --web-port 9090

# Keep Uvicorn logs in the foreground or change their verbosity
run --mode web --web-foreground-logs --web-log-level debug

# Use a custom config file
run --mode web --config /opt/console.conf
```

Open `http://<host>:8080` in a browser. Log in with a local Linux system account
(authentication is handled via PAM).

#### Web UI Pages

| Path | Description |
|---|---|
| `/` | Dashboard — system overview |
| `/peers` | Peer configuration |
| `/connected-peers` | Live connected peer status |
| `/topology` | Public, read-only live network topology |
| `/call-records` | Authenticated completed-call search in SQLite |
| `/system-watch` | Live system watch peer status tiles |
| `/edit-peers` | Edit peer entries |
| `/talkgroups` | Talkgroup configuration |
| `/radio-ids` | Configured radio ID ACL viewer |
| `/radio` | Radio operations (RID inhibit/uninhibit, paging, status) |
| `/services` | Service control (start, stop, reload) |
| `/logs` | System log viewer |
| `/console` | Live CLI terminal via WebSocket |

#### Web UI Environment Variables

| Variable | Default | Description |
|---|---|---|
| `WEB_SESSION_SECRET` | auto-derived | Session signing key (≥ 32 characters recommended) |
| `WEB_ROOT_PATH` | *(empty)* | URL prefix when hosted behind a reverse proxy (e.g. `/dvmmgmt`) |
| `WEB_PAM_SERVICE` | `login` | PAM service name used for authentication |
| `WEB_SECURE_COOKIE` | `0` | Set to `1` to mark session cookies as HTTPS-only |

Sessions expire after 12 hours of inactivity.

### Quick Launcher

```bash
# Start the CLI
run

# Force specific mode
run --mode cli
run --mode web
```

## Configuration

- `/opt/console.conf` - Main console configuration (override with `--config`)
- `SYSTEM_WATCH_WEBSOCKET_URL` in `/opt/console.conf` - Upstream websocket endpoint consumed by the System Watch page
- `SYSTEM_WATCH_ENABLED` in `/opt/console.conf` - Set to `0` to disable the System Watch page and websocket endpoint

### Federation (Single Pane of Glass)

Federation keeps the browser connected to the local web/API instance only. When a remote target is selected,
the local server proxies `/api/*`, `/stream/*`, and browser console websocket traffic to the selected remote node.

Add these keys in `/opt/console.conf`:

- `FEDERATION_ENABLED=1`
- `FEDERATION_NODE_ID="local"`
- `FEDERATION_SHARED_SECRET="<long-random-secret>"`
- `FEDERATION_TIMEOUT_SEC=8`
- `FEDERATION_AUTH_WINDOW_SEC=30`
- `FEDERATION_TLS_VERIFY=1`

Define remote targets using indexed blocks:

- `FEDERATION_NODE_1_ID="site-a"`
- `FEDERATION_NODE_1_NAME="Site A"`
- `FEDERATION_NODE_1_URL="https://10.0.1.10:8080"`
- `FEDERATION_NODE_1_ENABLED=1`

Notes:

- Federation server-to-server authentication uses a single global shared secret with signed request headers.
- In federated mode, mutating actions are limited to radio commands, service management, and allowlisted configuration-file operations.

## Architecture

```
dvmfnemgmt/
├── core/           # Core functionality (API client, config, process mgmt)
├── cli/            # Cisco IOS-style CLI implementation
├── web/            # FastAPI + HTMX web interface
│   ├── app.py      # Application factory, routes, PAM auth
│   ├── routes/     # HTMX API endpoints and streaming
│   ├── templates/  # Jinja2 HTML templates
│   └── static/     # CSS, JS, and other static assets
├── operations/     # Business logic (FNE health, calls, RIDs, TGs)
└── utils/          # Utilities (network, formatting, shell)
```

## License

This project is licensed under the GPLv2 License - see the [LICENSE](LICENSE) file for details. Use of this project is intended, for amateur and/or educational use ONLY. Any other use is at the risk of user and all commercial purposes is strictly discouraged.

**THIS SOFTWARE MUST NEVER BE USED IN PUBLIC SAFETY OR LIFE SAFETY CRITICAL APPLICATIONS! This software project is provided solely for personal, non-commercial, hobbyist use; any commercial, professional, governmental, or other non-hobbyist use is strictly discouraged, fully unsupported and expressly disclaimed by the authors.**

By using this software, you agree to indemnify, defend, and hold harmless the authors, contributors, and affiliated  parties from and against any and all claims, liabilities, damages, losses, or expenses (including reasonable  attorneys’ fees) arising out of or relating to any unlawful, unauthorized, or improper use of the software.

## FNE health, topology, and call records

Use `show fne health` for the same configured FNE health targets shown on the
dashboard. With no explicit targets, the system FNE is used. Endpoint errors are
reported as unreachable without displaying credentials.

`/topology` opens a standalone, public, read-only view of the local system FNE.
Its sanitized `/ws/topology` feed and `/stream/topology` SSE fallback omit API
credentials, peer passwords, and network endpoint settings. REST snapshots are
shared across viewers; SysView channel updates are batched. This view always
shows the local FNE, independently of the selected federation target.
`SYSTEM_WATCH_ENABLED=0` disables the System Watch page and SysView connection;
topology still obtains its REST snapshots. Configure
`SYSTEM_WATCH_WEBSOCKET_URL` for live channel and call events.

Topology tracks remain orange for TX and blue for RX. In Fancy animation mode,
each active protocol contributes one staggered pulse per cycle on its shared
track, independent of call or talkgroup counts. Pulse colors are amber for DMR,
cyan for P25, violet for NXDN, green for P25P2, coral for Analog, and gray for
unknown modes. Minimal animation and reduced-motion settings retain their
existing behavior; large-topology rendering retains its global pulse limit.

When a call's originating peer is absent from the topology, its visible receive
tracks start at the local FNE and extend to eligible downstream peers. Existing
talkgroup inclusion, exclusion, active, and affiliation rules still apply. If no
talkgroup rule is available, downstream peers are included; these tracks show
the inferred distribution path rather than confirmed reception at each peer.
Fallback requires a positive originating peer ID, normally supplied by a REST
grant. Peerless SysView events do not independently generate fallback tracks or
contribute to link call counts, even between grant snapshots.
Once a successful REST grant snapshot is available, link routes are restricted
to its granted origins, sources, and talkgroups. CALLS counts distinct matching
active SysView streams, including separate P25 and analog legs; TGS counts unique
granted talkgroups on each link. A grant without matching stream data supplies
one call as a fallback. Failed grant queries retain the last successful list;
a successful empty list clears it. SysView still supplies channel state and
stream start/end events.

Set `METRICS_DB_FILE="/opt/dvm/metrics.db"` in `console.conf` to an existing FNE
SQLite metrics database, and enable SQLite metrics recording in the FNE itself.
The default is unset. The management process needs read access to the database
and any SQLite WAL/SHM files. It opens the database read-only and never creates
or migrates it. `/call-records` requires login and supports TGID, originating peer,
mode, completion-time range, and pagination (up to 100 rows). Missing configuration,
missing files, and incompatible schemas are displayed as errors.

CLI example: `show call-records --tgid 100 --mode P25 --page 1 --page-size 25`.
CLI completion-time filters use `--start-time` and `--end-time` (inclusive
ISO-8601 bounds). CLI and web call records resolve names from the system RID and
talkgroup ACLs. `show radio-ids` displays the configured system RID entries.

The topology history endpoint `/stream/topology/history` exposes at most 5,000
completed calls from the last two hours, caches results for 30 seconds, and uses
a bounded query deadline. Without an available database, topology remains live
and starts with an empty call history.

Federation remains specific to this public edition's `x-dvmmgmt-fed-*` signed
headers.

## Verification

Install development dependencies with `pip install -e '.[dev]'`, then run
`python -m unittest discover -s tests -v` from this directory. The tests use
mock FNE responses, ASGI requests, and temporary SQLite fixtures; no live radio
system is needed.

The System Watch control-events panel hides Call Term opcode `0F` by default.
Clear **Hide Call Term Opcode** to include newly arriving termination events.
Hidden events are not added to the trace buffer. The opcode filter remains
available alongside this toggle.

### Peer provisioning configurations

The Peer Management starter wizard can generate conventional/enhanced host,
trunked-site (control and voice peers), and bridge configurations. By default it
only downloads YAML or ZIP packages and exposes no provisioned-file edit buttons.

To save directly for FNE provisioning, configure `console.conf`:

```bash
PEER_PROVISIONING_ENABLED=true
PEER_PROVISIONING_PATH="/opt/dvm/provisioning"
```

Use an absolute path matching the FNE's `master.provisioning.filePath`, and enable
FNE provisioning separately. The management service needs write access and the
FNE needs read access. New files use mode `0640` and new directories request `0750`;
existing file modes are preserved on overwrite. Run under the same service account,
or configure a shared group and group inheritance on the storage directory so the
FNE can read newly created assets. Restart the management service after changing these settings.
For a federated target, configure these settings on that target's management service.

The wizard's final action becomes **Save to peer provisioning**. It writes
`<path>/<peerId>/config.yml` and, for hosts, `<path>/<peerId>/iden_table.dat`.
Trunked generation writes each selected control/voice peer's configuration and
an independent copy of the generated identifier table. Managed hosts enable
`network.remoteProvision`, `network.enable`, and `network.updateLookups`; bridges
enable `remoteProvision` without introducing an unsupported lookup option.
The generated files retain their comments and the existing configuration notice.

Running the wizard again overwrites the current files and creates timestamped
`.backup.*` files beside them. Switching a peer to a bridge also backs up and
removes a stale host identifier table. YAML and identifier files are replaced
individually; changes across several files or peers are not an atomic transaction.
Peer startup must use a local bootstrap configured for remote provisioning.

Peers with existing files show **Edit YAML** and **Edit identifiers** links.
These are always visible in the Provisioning column on Edit Peers and open a
peer-specific editor containing only that peer’s files, including validation, backups,
restore, and backup deletion.
Saving an edit creates a backup; editing never changes the local bootstrap.
Only fixed asset names inside numeric peer directories are available, and
symbolic-link assets or peer directories are rejected. The editor's existing
2 MiB limit applies. Turning provisioning support off hides these links and
removes dynamic access to the files, while leaving the starter downloads available.

Provisioned files are excluded from the local FNE Configuration page. The peer
editor lists at most `config.yml` and `iden_table.dat` for the selected peer;
rows without stored files show **No provisioned files**.

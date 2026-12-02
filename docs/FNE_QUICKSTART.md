# FNE quickstart: DVM, SysView, and dvmfnemgmt

This guide installs a single standalone FNE, SysView's WebSocket service, and
**dvmfnemgmt** on a Debian/Ubuntu Linux machine using systemd. DVM is deployed to
`/opt/dvm`, including its binaries in `/opt/dvm/bin`. No modem is needed to run
the FNE; carrying radio traffic requires separately configured downstream peers.

Use the source revision containing `tools/dvmfnemgmt`. The management application
is a work in progress and currently unsupported; see its
[README](../tools/dvmfnemgmt/README.md). Review the project's license and usage
restrictions before deployment. This software must never be used in public
safety or life safety critical applications.

DVMProject support will not troubleshoot or validate AI-generated or AI-modified
configurations. Use the [official configuration generator](../tools/dvmcfggen/README.md)
for supported DVMHost configuration tasks and the annotated examples for FNE and
SysView. The generator documents DVMHost/RF configurations; do not assume its
validator validates FNE or SysView files. This guide describes settings to review
rather than supplying a replacement FNE YAML file.

## 1. Understand the services and ports

| Component | Purpose | Endpoint used here |
| --- | --- | --- |
| `dvmfne` | Peer traffic and metadata | UDP 62031 and 62032 |
| FNE REST API | Inventory, health, grants, and management | HTTP on 127.0.0.1:9990 |
| `sysview -ws` | Connects as an FNE peer and provides live events | WebSocket TCP 8443 |
| `dvmfnemgmt` | Browser management, topology, and System Watch | HTTP on 127.0.0.1:8080 |

The web server queries REST and connects to SysView on the server side. Browsers
connect to the management application, so they do not need direct access to
9990 or 8443. SysView's native listener has no authentication or TLS and binds
an IPv4 listener; restrict TCP 8443 using the host/network firewall. Its URL is
`ws://`, despite the port number. Allow UDP 62031–62032 only from intended peers.

## 2. Install dependencies and clone

Run these commands on the deployment machine with a sudo-capable account. A
native x86-64 Debian/Ubuntu installation is the baseline here; cross-compilation
and RF host setup are outside this guide.

```sh
sudo apt-get update
sudo apt-get install -y git build-essential cmake libasio-dev libncurses-dev \
    libssl-dev libdw-dev elfutils python3 python3-venv python3-pip libpam0g

git clone --recurse-submodules https://github.com/DVMProject/dvmhost.git
cd dvmhost
```

All source-relative commands below run from this `dvmhost` checkout. If already
working in the enclosing DVM superproject, enter its `dvmhost` submodule and use
an independent build directory as below. You do not need to build proprietary
superproject executables for this deployment. CMake downloads additional
libraries, including FinalCut and WebSocket++; configuring requires network
access.

## 3. Compile the required binaries

```sh
cmake -S . -B build-fne -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DENABLE_TUI_SUPPORT=ON -DDISABLE_TUI_APPS=OFF \
    -DDISABLE_WEBSOCKETS=OFF -DSHARED_LIBS=OFF
cmake --build build-fne --target dvmhost dvmfne sysview dvmcmd tged peered dvmbridge dvmpatch -j6
```

Keep TUI support enabled: it also controls whether SysView and the ACL editing
tools are built. `-ws` selects SysView's headless WebSocket mode at runtime.
Building static project libraries avoids a separate DVM shared-library deployment;
the binaries still need their operating-system libraries. The additional host,
bridge, and patch binaries are required by the legacy install target used below.
Build them first: the custom install target does not declare build dependencies.

`-G "Unix Makefiles"` explicitly generates a Makefile. The commands above use
CMake's build wrapper; the equivalent compilation command is
`make -C build-fne -j6 dvmhost dvmfne sysview dvmcmd tged peered dvmbridge dvmpatch`.
Use `cmake --build build-fne --target help` to list the generated targets.

## 4. Deploy DVM to /opt/dvm

These are first-install commands. On an existing installation, back up
`/opt/dvm` and stop its services before replacing binaries; preserve the live
configuration and database instead of copying examples over them.

Use the generated `old_install` target to install the DVM binaries, example
configurations, launcher scripts, and legacy data files into `/opt/dvm`:

```sh
sudo cmake --build build-fne --target old_install -j6
```

This is equivalent to `sudo make -C build-fne -j6 old_install`. Keep the
`RelWithDebInfo` symbols: do not run the `strip` target. The standard `install`
target uses the system install layout; `old_install` explicitly uses `/opt/dvm`.
`old_install-service` configures a legacy host service rather than the three
systemd units provided later in this guide. Use those units to supervise this
deployment instead of the installed legacy launcher/watchdog scripts.

The legacy installer does not copy every FNE lookup example or schema. Install
the remaining files before creating the live configuration:

```sh
sudo install -m 0644 configs/rid_alias.example.dat configs/peer_list.example.dat \
    configs/adj_site_map.example.yml /opt/dvm/
sudo install -m 0644 configs/schema/*.json /opt/dvm/schema/
```

Create the live configuration filenames from the installed examples. These
first-install commands deliberately preserve the installed example files:

```sh
sudo install -m 0600 /opt/dvm/fne-config.example.yml /opt/dvm/fne-config.yml
sudo install -m 0600 /opt/dvm/fne-sysview.example.yml /opt/dvm/fne-sysview.yml
sudo install -m 0644 /opt/dvm/talkgroup_rules.example.yml /opt/dvm/talkgroup_rules.yml
sudo install -m 0644 /opt/dvm/rid_acl.example.dat /opt/dvm/rid_acl.dat
sudo install -m 0644 /opt/dvm/rid_alias.example.dat /opt/dvm/rid_alias.dat
sudo install -m 0600 /opt/dvm/peer_list.example.dat /opt/dvm/peer_list.dat
sudo install -m 0644 /opt/dvm/adj_site_map.example.yml /opt/dvm/adj_site_map.yml
sudo install -m 0644 /opt/dvm/iden_table.example.dat /opt/dvm/iden_table.dat
```

The resulting layout is:

```text
/opt/dvm/
  bin/                  dvmfne, sysview, dvmcmd, tged, peered, and other installed binaries
  fne-config.yml        FNE configuration
  fne-sysview.yml       SysView configuration
  talkgroup_rules.yml   Routing policy
  rid_acl.dat           Radio ID policy
  rid_alias.dat         Radio aliases
  peer_list.dat         Peer authentication/policy
  adj_site_map.yml      Adjacent site map
  iden_table.dat        Channel identity table
  schema/               Configuration schemas
  log/                  File logs
  metrics.db            Created by FNE if SQLite metrics are enabled
```

The working directory will be `/opt/dvm`, so example-relative paths resolve
there. Prefer absolute paths when customizing the files. The installation also
contains examples and utilities for other DVM components; this guide starts only
the FNE, SysView, and management application.

## 5. Configure the standalone FNE

Open `/opt/dvm/fne-config.yml` with `sudoedit` and review the full annotated
[FNE example](../configs/fne-config.example.yml). In particular:

1. Read the usage acknowledgment and set `iAgreeNotToBeStupid` only if you accept
   its terms. The example intentionally leaves it false.
2. Set `daemon` to false for systemd. Choose a unique `master.peerId` and a
   meaningful `system.identity`; each downstream peer and SysView also needs its
   own unique peer ID.
3. Review `master.address`, `master.port` (62031 here), and `master.password`.
   Replace example credentials. If enabling network encryption, configure the
   matching encryption flag and PSK on every peer, including SysView.
4. Disable each example upstream entry using its `peers[].enable` setting for
   this standalone installation. The example enables `MASTERFNE` at localhost
   port 32090; that is not an upstream provided by this guide.
5. Enable `system.restEnable`, keep `system.restAddress` at `127.0.0.1`, set
   `system.restPort` to 9990, and choose a strong `system.restPassword`.
   `system.restSsl` can remain false for these local connections.
6. Check `master.talkgroup_rules.file`, `master.adj_site_map.file`,
   `system.radio_id.file`, and `system.radio_alias.file` against the deployed
   files. Configure actual radio IDs and an active talkgroup for your test.
   Review affiliation requirements, inclusion/exclusion lists, and RID policy;
   successfully connecting a peer does not automatically authorize traffic.
7. Review `system.peer_acl`. If enabled, populate `peer_list.dat` with permitted
   peer IDs and passwords, including SysView. Use the documented CSV format;
   the example file contains commented examples rather than active entries.
8. For file logs, set `log.useSyslog` false and `log.filePath` to `/opt/dvm/log`.
   Keep `log.fileRoot` meaningful (for example, the existing `DVM-FNE`).
9. To populate the web call-record view, enable both `master.metrics.enable` and
   `master.metrics.sqlite.enable`, and set `master.metrics.sqlite.file` to
   `/opt/dvm/metrics.db`. InfluxDB is not required. FNE creates the database;
   the management UI only reads it.

Leave optional TUN, KMF/OTAR, crypto-container, and upstream services disabled
unless you are intentionally configuring those features. Review the system IDs
and protocol traffic enable flags against your intended network.

## 6. Configure SysView

Edit `/opt/dvm/fne-sysview.yml`, using the
[SysView example](../configs/fne-sysview.example.yml):

| Setting | Required relationship |
| --- | --- |
| `daemon` | false |
| `fne.masterAddress` | 127.0.0.1 for this same-machine deployment |
| `fne.masterPort` | FNE `master.port` (62031) |
| `fne.peerId` | A unique peer ID, different from FNE and other peers |
| `fne.password` | Appropriate FNE peer authentication password |
| `fne.encrypted`, `fne.presharedKey` | Match the FNE network encryption settings |
| `fne.restAddress` | 127.0.0.1 |
| `fne.restPort` | 9990 |
| `fne.restPassword` | FNE `system.restPassword` |
| `fne.restSsl` | false for the local HTTP REST endpoint |
| `websocket.port` | 8443 |
| `radio_id.file`, `talkgroup_rules.file`, `iden_table.file` | Files deployed under /opt/dvm |
| `log.filePath` | /opt/dvm/log |

The peer password and REST password serve different connections. When peer ACLs
are enabled, ensure SysView's ID/password is admitted by that ACL. Also review
routing policy if SysView connects but does not receive the traffic you expect.

## 7. Install dvmfnemgmt under /opt/dvmfnemgmt

Deploy its source, wrapper, templates, and static assets together. Use a virtual
environment with dependencies from `pyproject.toml` rather than system-wide pip.

```sh
sudo cmake --build build-fne --target install-dvmfnemgmt -j6
sudo python3 -m venv /opt/dvmfnemgmt/.venv
sudo /opt/dvmfnemgmt/.venv/bin/python -m pip install /opt/dvmfnemgmt
sudo install -m 0600 tools/dvmfnemgmt/console.example.conf /opt/dvm/console.conf
```

The target is equivalent to `sudo make -C build-fne -j6 install-dvmfnemgmt`.
It copies the application, templates, assets, and example configuration into
`/opt/dvmfnemgmt`, excluding local environments and caches. It preserves live
configuration and an existing virtual environment. The separate Python commands
create that environment and install the dependencies; they require package-index
access. Re-run pip installation after updating the application.

This guide passes `--config /opt/dvm/console.conf` explicitly; the application's
otherwise-default location is `/opt/console.conf`.

Edit `/opt/dvm/console.conf` and check:

- `API_HOST="127.0.0.1"`, `SYSTEM_PORT=9990`, and `SYSTEM_ACL` equal to the FNE's
  REST password. `SYSTEM_ACL` is not the FNE peer password.
- The enabled `FNE_HEALTH_NODE_1_*` entry: use this FNE's ID/name, localhost,
  port 9990, matching REST password, and SSL disabled. These explicit health
  settings must also match; they override the general endpoint for health polls.
- `SYSTEM_WATCH_ENABLED=1` and
  `SYSTEM_WATCH_WEBSOCKET_URL="ws://127.0.0.1:8443"`.
- `DVM_BIN_PATH="/opt/dvm/bin"` and the system TGID, RID, peer ACL, and adjacent
  site map paths point to the files installed above.
- Set `LOG_DIR="/opt/dvm/log"`. Syslog-specific views also need a real
  `LOG_FILE` and matching `LOG_PREFIX_SYSTEM` if you choose syslog logging.
- Uncomment `METRICS_DB_FILE="/opt/dvm/metrics.db"` if FNE SQLite recording is
  enabled. The application needs access to the database and its WAL/SHM files.
- Optionally enable `CONFIG_FILE_1_NAME` and `CONFIG_FILE_1_PATH`, with the latter
  set to `/opt/dvm/fne-config.yml`, to expose that file in the web editor.

Leave federation disabled for this installation. Web login uses a local Linux
account through PAM (`login` by default); it does not use `SYSTEM_ACL`. Ensure
your intended login account has a usable local password and is allowed by PAM.

## 8. Verify foreground startup

Before adding services, use separate terminals to run:

```sh
cd /opt/dvm
sudo ./bin/dvmfne -f -c /opt/dvm/fne-config.yml
```

```sh
cd /opt/dvm
sudo ./bin/sysview -ws -f -c /opt/dvm/fne-sysview.yml
```

```sh
sudo /opt/dvmfnemgmt/.venv/bin/python -m dvmfnemgmt \
    --mode web --config /opt/dvm/console.conf \
    --web-host 127.0.0.1 --web-port 8080 --web-foreground-logs
```

From your workstation, forward the local web port:

```sh
ssh -L 8080:127.0.0.1:8080 YOUR_USER@FNE_HOST
```

Open `http://127.0.0.1:8080` on the workstation and sign in using the FNE machine's
local Linux account. Confirm the dashboard reaches the FNE, Connected Peers
includes SysView, and System Watch connects. An empty FNE can report idle and
have no call events; it is not evidence of a failed installation. Inventory
updates are periodic rather than immediate.

Stop all three foreground processes with Ctrl-C before enabling systemd units.

## 9. Run the services at boot

Create the following unit files using `sudoedit`. These examples run as root to
support PAM authentication, configuration editing, and process control in a
single-machine management installation. Keep the management listener on loopback
and access it through the SSH tunnel. A different service account requires
appropriate file permissions, PAM access, and permission to signal managed
processes.

`/etc/systemd/system/dvmfne.service`:

```ini
[Unit]
Description=DVM FNE
Wants=network-online.target
After=network-online.target

[Service]
Type=simple
WorkingDirectory=/opt/dvm
ExecStart=/opt/dvm/bin/dvmfne -f -c /opt/dvm/fne-config.yml
Restart=always
RestartSec=5
LimitNOFILE=32768

[Install]
WantedBy=multi-user.target
```

`/etc/systemd/system/dvm-sysview.service`:

```ini
[Unit]
Description=DVM SysView WebSocket service
Wants=dvmfne.service
After=network-online.target dvmfne.service

[Service]
Type=simple
WorkingDirectory=/opt/dvm
ExecStart=/opt/dvm/bin/sysview -ws -f -c /opt/dvm/fne-sysview.yml
Restart=always
RestartSec=5

[Install]
WantedBy=multi-user.target
```

`/etc/systemd/system/dvmfnemgmt.service`:

```ini
[Unit]
Description=DVM FNE web management
Wants=dvmfne.service dvm-sysview.service
After=network-online.target dvmfne.service dvm-sysview.service

[Service]
Type=simple
WorkingDirectory=/opt/dvm
EnvironmentFile=/opt/dvm/web.env
ExecStart=/opt/dvmfnemgmt/.venv/bin/python -m dvmfnemgmt --mode web --config /opt/dvm/console.conf --web-host 127.0.0.1 --web-port 8080 --web-foreground-logs
Restart=always
RestartSec=5

[Install]
WantedBy=multi-user.target
```

Create a persistent session signing secret and start the services:

```sh
sudo sh -c 'umask 077; printf "WEB_SESSION_SECRET=%s\n" "$(openssl rand -hex 32)" > /opt/dvm/web.env'
sudo systemctl daemon-reload
sudo systemctl enable --now dvmfne.service dvm-sysview.service dvmfnemgmt.service
sudo systemctl status dvmfne.service dvm-sysview.service dvmfnemgmt.service
```

Generate `web.env` once; replacing the secret invalidates existing web sessions.
`After=` controls process ordering, not readiness, so allow time for peer
connection and REST polling during startup.

The UI's restart implementation stops processes and relies on a supervisor to
bring them back. `Restart=always` provides that behavior even after a clean
SIGTERM. Use `systemctl stop` for an intentional shutdown and `systemctl start`
to start a stopped unit. Do not also run legacy start/watchdog scripts for these
same instances.

For direct browser access beyond an SSH tunnel, deploy an HTTPS reverse proxy
that supports WebSocket upgrades and streaming. Set `WEB_SECURE_COOKIE=1` behind
HTTPS, and set `WEB_ROOT_PATH` if hosting below a URL prefix. The `/topology`
page is intentionally public/read-only; account for that when exposing the app.

## 10. Connect a peer and check actual traffic

Configure a downstream DVMHost or other supported peer using its own documented
setup. Point it at the FNE machine's reachable address and UDP port 62031, assign
a unique peer ID, and match the peer authentication/encryption settings. Permit
both traffic and metadata UDP ports through any firewall/NAT. With peer ACLs
enabled, add the peer to the FNE's ACL first.

Use a radio ID and TGID admitted by your policy. Verify that the peer appears
connected, that intended recipients receive a test call, and that SysView/System
Watch show the expected activity. With SQLite enabled, verify that a completed
call appears in Call Records. RF reception/transmission and end-to-end audio
require your own equipment and operational checks; a running process or REST
response alone does not establish interoperability.

Useful diagnostics:

```sh
sudo journalctl -u dvmfne -u dvm-sysview -u dvmfnemgmt -n 100 --no-pager
sudo ss -lntup
```

| Symptom | Check |
| --- | --- |
| FNE exits immediately | Usage acknowledgment, YAML errors, file paths, port conflicts, startup logs |
| Repeated attempts to reach localhost:32090 | Disable the example upstream peer |
| UI cannot reach FNE | REST enabled on 9990; API host, port, password; explicit health target settings |
| SysView cannot connect | Unique peer ID, peer ACL/password, traffic port, encryption settings |
| Inventory works but live events are absent | SysView `-ws`, WebSocket build support, URL/port, actual peer traffic and routing policy |
| Peer connects but calls are denied | RID/TG policy, active talkgroup, affiliation and inclusion/exclusion rules |
| Call Records errors or stays empty | Both metrics enables, database path/access, completed test call |
| Web login fails | Linux password/PAM policy; FNE REST credentials are unrelated |
| Service restarts unexpectedly | Duplicate watchdogs/processes, startup logs, port collisions |

## References

- [DVMHost build instructions](../README.md)
- [FNE REST API](TN.1100%20-%20FNE%20REST%20API%20Documentation.md)
- [SysView WebSocket output](TN.1102%20-%20SysView%20WebSocket%20Output.md)
- [dvmfnemgmt README](../tools/dvmfnemgmt/README.md)
- [FNE example configuration](../configs/fne-config.example.yml)
- [SysView example configuration](../configs/fne-sysview.example.yml)

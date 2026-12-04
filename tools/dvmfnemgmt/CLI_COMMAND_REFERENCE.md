# Digital Voice Modem - FNE CLI/Web UI Management Platform - CLI Command Reference

Complete reference for all commands available in the DVM Management CLI.

## Mode System

The CLI uses a two-level mode system similar to Cisco IOS:

- **User Mode** (`dvmmgmt>`) - Basic commands only
- **Privileged Mode** (`dvmmgmt#`) - Full access to all commands

### Mode Commands

```
enable              - Enter privileged mode (required for most commands)
disable             - Exit privileged mode
exit                - Exit CLI
quit                - Alias for exit
```

## Show Commands

Display system information (available in privileged mode):

### System Information

```bash
show version                            # Display software version
show processes                          # Show running DVM processes
show processes --threads                # Show processes with thread information
show processes --workers                # Show processes with worker threads
show processes --all                    # Show all processes (including watchdog/grep)
show stats                              # Display FNE statistics
```

### Logs

```bash
show logs system                        # Show system FNE records

# Log options:
show logs <type> --lines 100            # Show last 100 lines
show logs <type> --filter ERROR         # Search the full log with an extended regex
show logs <type> --tail                 # Follow new matching records
```

### Peers

```bash
show peers                              # Show all peers
```

### Network Topology

```bash
show spanning-tree                      # Display network spanning tree topology (sorted by peer ID)
```

## Radio Commands

Radio ID operations (requires privileged mode):

```bash
radio inhibit <RID>                     # Inhibit a radio ID
radio inhibit <RID> --peer-id <ID>      # Inhibit on specific peer

radio uninhibit <RID>                   # Uninhibit a radio ID
radio uninhibit <RID> --peer-id <ID>    # Uninhibit on specific peer

radio page <RID>                        # Page a radio ID
radio page <RID> --peer-id <ID>         # Page on specific peer

radio check <RID>                       # Check radio ID status
radio check <RID> --peer-id <ID>        # Check on specific peer
```

## FNE Management Commands

FNE-specific system operations (requires privileged mode):

```bash
fne force-update                        # Force immediate update to all peers
fne reset-peer <peer-id>                 # Reset a peer connection
fne rid-commit                          # Save RID ACL changes to disk
fne tgid-commit                         # Save TGID ACL changes to disk
fne peer-commit                         # Save peer ACL changes to disk
fne reset-total-calls-counter           # Reset total calls counter
fne reset-active-calls-counter          # Reset active calls counter
fne reset-call-collisions-counter       # Reset call collisions counter
```

Use `show fne …` for read-only reports. The old read-only `fne …` forms
are removed. Use `reload rids`, `reload talkgroups`, `reload peer-list`, or
`reload crypto` to reload configuration. Commit commands save in-memory ACL
changes to disk.

## Reload Commands

Restart services and reload configuration (requires privileged mode):

```bash
reload service fne                      # Restart FNE service

reload rids                             # Reload radio IDs

reload talkgroups                       # Reload talkgroups
```

## Peer Commands

Peer connection management (requires privileged mode):

**Note**: Peer ACL files are CSV format with the following fields:
- `peer_id,password,replica,peer_name,request_key,can_inhibit,call_priority,jitter,max_size,max_wait,telephone_interconnect,allow_unit_to_unit`

The final two fields are backward compatible: telephone interconnect defaults to
disabled and unit-to-unit traffic defaults to allowed when they are omitted.

```bash
peer list                               # List all peers

peer add <ID> <password> [options]

# Peer add options:
  --name NAME           Peer name/description
  --replica {0,1}       Replica flag (default: 0)
  --require-key {0,1}   Require encryption key (default: 0)
  --can-inhibit {0,1}   Can inhibit flag (default: 0)
  --telephone-interconnect {0,1}  Telephone interconnect gateway (default: 0)
  --allow-unit-to-unit {0,1}      Allow unit-to-unit traffic (default: 1)

peer remove <ID>                        # Remove peer

peer enable <ID>                        # Enable peer

peer disable <ID>                       # Disable peer

peer edit                               # Edit peers interactively (opens peered/nano/vi)
```

## Examples

### Common Workflows

#### Check System Status

```bash
dvmmgmt> enable
dvmmgmt# show version
dvmmgmt# show processes
dvmmgmt# show stats
dvmmgmt# show network
```

#### Manage Radio IDs

```bash
dvmmgmt# radio inhibit 1234567
dvmmgmt# radio check 1234567
dvmmgmt# radio uninhibit 1234567
```

#### Manage Peers

```bash
dvmmgmt# show peers
dvmmgmt# peer add 1001 MyPassword --name "Site1"
dvmmgmt# peer list
```

## Keyboard Shortcuts

- `Tab` - Command completion
- `?` - Context-sensitive help
- `Ctrl+D` - Exit CLI
- `Ctrl+C` - Interrupt current command
- `Up/Down` - Command history
- `Ctrl+R` - Reverse search history

## Tips

1. Use Tab completion to discover available commands
2. Add `?` after any command to see available options
3. Most commands support `--help` for detailed usage
4. Use `show` commands to verify changes before reloading
5. Create backups before making significant changes
6. Use `--watch` flags for real-time monitoring
7. Combine filters with log commands for targeted troubleshooting

## Command Categories

### Monitoring

- `show processes` - Process status
- `show stats` - FNE statistics  

### Configuration

- `peer add/remove` - Peer management

### Operations

- `reload service` - Service control
- `reload rids/talkgroups` - Config reloads

### Troubleshooting

- `show logs` - Log viewing
- `radio check` - Radio status

## FNE health and completed calls

Read-only FNE reports are available without enable mode:

```text
show fne version
show fne peer-list
show fne peer-count
show fne tgid-list
show fne affiliations
show fne unit-registrations     # alias: unit-regs
show fne grants
show fne health
show radio-ids                 # configured system RID ACL entries
```

All `fne` commands are management operations and require enable mode.
Read-only reports are available only under `show fne`. `show fne health` reports health
and alarms for the configured FNE health targets.

`show call-records [--tgid ID] [--peer ID] [--mode MODE] [--start-time TIME] [--end-time TIME] [--page N] [--page-size N]`
queries the existing SQLite database configured by `METRICS_DB_FILE`. Modes are
`Analog`, `DMR`, `NXDN`, `P25`, and `P25 Phase 2` (quote modes containing spaces).
Page sizes range from 1 to 100. Records are ordered newest first. Database reads
do not require CLI enable mode; database configuration and permissions still apply.

The launcher defaults to CLI; `--mode auto` remains a compatible alias for CLI.
There is no TUI mode.

Time filters are inclusive completion-time bounds in ISO-8601 format. If both
bounds are given, use the same timezone format. For example:

```text
show call-records --mode P25 --start-time 2026-12-01T00:00:00 --end-time 2026-12-02T00:00:00
```

Source RID names come from the system RID ACL; TGID names come from the system
talkgroup ACL. Missing names leave numeric IDs visible. Page numbers past the
last matching page are clamped to that page. The public tool queries SQLite
completed calls only; legacy-log queries and their source-RID filter are not
supported.

### Temporary peer diagnostic suppression

Use privileged FNE commands to silence diagnostic transfers received from a peer
or inclusive range of peer IDs. Report commands are available without enable:

```text
show fne peer-diagnostics
fne peer-diagnostics silence 123456 --seconds 600
fne peer-diagnostics silence 123000 --end-peer 123999 --seconds 3600
fne peer-diagnostics resume 123456
fne peer-diagnostics resume 123000 --end-peer 123999
```

Silence defaults to 600 seconds; valid durations are 1 through 86400 seconds.
Peer IDs must be 1 through 999999998. Rules expire automatically, survive peer
reconnects, and are cleared when the FNE restarts. They also cover peers that
connect after the rule is created. An update replaces the duration only within
its requested range; resuming part of a range preserves suppression outside it.
At most 1024 active range fragments are allowed; an update exceeding this limit
fails without changing active rules.

The authenticated REST interface is `GET /peer/diagnostics` to list rules and
`PUT /peer/diagnostics` to change them. PUT requires integer `peerId`,
`endPeerId` (use the same ID for one peer), and `durationSeconds` (zero resumes):

```json
{"peerId":123000,"endPeerId":123999,"durationSeconds":600}
```

GET returns `status: 200` and a `rules` array with `peerId`, `endPeerId`, and
`remainingSeconds`. This suppresses received diagnostic log and diagnostic
metrics output at the FNE. Peer-local logging, activity logs, status messages,
voice traffic, and the global diagnostic-transfer setting retain their existing
behavior. Suppression does not instruct the peer to stop transmitting logs.

### Multiple FNEs

Diagnostic rules are local to each FNE. Use the configured FNE target list to
control another FNE or all enabled targets from the same CLI session:

```text
show fne targets
show fne peer-diagnostics --all-targets
fne peer-diagnostics silence 1000519 --target CR2 --seconds 600
show fne peer-diagnostics --target CR2
fne peer-diagnostics silence 1000000 --end-peer 1000999 --all-targets --seconds 600
fne peer-diagnostics resume 1000519 --all-targets
```

`--target` accepts a configured target ID (exact match) or display name
(case-insensitive; quote names containing spaces). IDs take precedence over
names. Unknown, disabled, or ambiguous targets are rejected. `--target` and
`--all-targets` are mutually exclusive. Omitting both uses the primary
`API_HOST`/`SYSTEM_PORT` endpoint; each command prints its selected endpoint.

Targets reuse the existing `FNE_HEALTH_NODE_<n>_*` entries in `console.conf`,
including each target's host, port, REST ACL, SSL settings, and enabled flag.
`show fne targets` lists the enabled IDs, names, and endpoints without passwords.
If no target entries exist, the primary system is the fallback target. If entries
exist but all are disabled, explicit target operations fail without sending requests.

`--all-targets` contacts every enabled configured FNE independently and reports
success or failure per target plus a summary. It does not discover other FNEs or
propagate rules through the FNE network, and it does not roll back successful
updates if another target fails. Configure every FNE that needs the rule.

### FNE target selection for reports and management

The following commands accept mutually exclusive `--target <ID-or-name>` and
`--all-targets` options, using the same enabled `FNE_HEALTH_NODE_<n>_*` endpoints
as peer diagnostics:

| Commands | Target behavior |
| --- | --- |
| `show fne version`, `peer-list`, `peer-count`, `tgid-list` | Query selected FNEs independently |
| `show fne affiliations`, `unit-registrations` (alias `unit-regs`), `grants` | Report each selected FNE's runtime state |
| `show fne health` | Filter health collection to selected FNEs |
| `show stats`, `show spanning-tree` | Show each FNE's statistics/version or topology |
| `fne force-update`, `reset-peer <peerId>` | Apply the operation to selected FNEs |
| `fne rid-commit`, `tgid-commit`, `peer-commit` | Persist ACLs on selected FNEs |
| `fne reset-total-calls-counter`, `reset-active-calls-counter`, `reset-call-collisions-counter` | Reset counters on selected FNEs |
| `reload rids`, `talkgroups`, `peer-list`, `crypto` | Request configuration reloads over each selected FNE's REST API |

```text
show fne targets
show fne peer-list --all-targets
show fne affiliations --target CR2
show fne health --target CR2
show stats --all-targets
show spanning-tree --target CR2
fne reset-peer 1000519 --target CR2
fne force-update --all-targets
reload talkgroups --all-targets
fne peer-commit --target CR2
```

Target IDs match exactly; display names match case-insensitively. IDs take
precedence over names. Unknown, disabled, or ambiguous selections fail before
sending requests. Each result identifies the endpoint, and all-target operations
continue after individual failures and print a success count. Successful updates
are not rolled back when another target fails.

Without target flags, existing behavior is preserved: health reports cover all
enabled configured targets; other reports and FNE operations use their existing
default endpoint, and reload commands retain their existing manager behavior.
Explicitly targeted reloads read files configured on the selected FNE; they do
not copy or edit the console's local files. Service/process restarts do not
support FNE target flags. SKYNET's `reload --system` and `show fne peer-list
--system public` cannot be combined with FNE target selectors.

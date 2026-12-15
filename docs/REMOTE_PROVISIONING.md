# Remote provisioning protocol, version 1

Host, bridge, and patch support startup provisioning with `network.remoteProvision`
(default `false`). When enabled, each program fetches and validates its assigned
bundle before initializing logging, hardware, audio, or traffic networking. Normal
RPTL/RPTK/RPTC registration follows initialization using the effective configuration.

Keep the FNE address, traffic port, peer ID, password, optional local traffic port,
and optional transport encryption settings in the local YAML. Other operational
settings come from the assignment. The local YAML is never overwritten. The host's
independent identifier table is held in memory and passed through the existing
lookup parser; no configuration or identifier-table files are written by startup.
Local configuration runs as before when `remoteProvision` is absent or false. The
minimal host bootstrap example is [`config.boot.example.yml`](../configs/config.boot.example.yml).
Add local transport encryption settings when required by the FNE.

Startup always requests a complete bundle on the metadata endpoint
at traffic port plus one, using an ephemeral local socket. It makes up to three
attempts with a 30-second timeout per attempt and fresh challenges. There is no
persistent cache or offline fallback. Timeout, invalid assets, and all non-bundle
statuses stop startup before operational initialization. Restart to apply changed
configuration; live reconfiguration and host setup/calibration modes are not included.

Managed configurations must enable central lookup updates. A managed host must also
set `network.enable: true`. Existing application validation and hardware constraints
still apply after composition. Bridge and patch already enable network lookup
updates in their traffic clients.

Bootstrap encryption accepts 64 hexadecimal characters and the legacy 32-character
form (doubled to 64). An invalid or missing key with `encrypted: true` stops startup.
Do not rely on the legacy traffic client's fallback to unencrypted operation when
provisioning is enabled.

## Transport and authentication

Provisioning uses FNE function `PROVISION` (`0x86`), subfunction `NOP` (`0xFF`),
over the existing metadata UDP endpoint (normally traffic port plus one).
Like `KEYS_INVENTORY`, it does not require an established traffic connection.
The request fits one frame; responses use the existing compressed `PacketBuffer`
format. No new fragmentation or acknowledgment format is introduced.

The FNE requires an explicit peer-list entry and that peer to pass the current
peer ACL. An assigned configuration in storage authorizes access to its assets.
A peer can retrieve only its own assignment. As in normal registration, a
peer-specific password is used when peer ACL enforcement is enabled and that
password is present; otherwise the FNE network password is used. Empty passwords
are rejected. Invalid authentication and unknown peers receive no response.

Requests and complete responses use HMAC-SHA256. The request includes a fresh
16-byte OpenSSL random challenge and Unix timestamp. The FNE accepts at most
60 seconds of clock skew. Responses authenticate that same challenge, identity,
status and asset bytes. This prevents acceptance of an old response
in a fresh transaction. Requests can be replayed during the clock-skew window;
there is no server-side nonce history in version 1. Both systems need reasonably
synchronized clocks. Password holders are trusted provisioning participants;
use peer-specific credentials to isolate identities.

Authentication does not encrypt YAML. The bootstrap client supports the existing
32-byte transport preshared key, which must match the FNE metadata encryption
settings when enabled. Provisioning payloads must never be packet-dumped by
application diagnostics when they contain secrets. The shared client disables
frame dumps; operators must also disable FNE metadata packet dumps in that case.

The client checks the source address and port, function/subfunction, stream ID,
peer identity, nonce, and MAC. Each retry uses a new nonce and stream ID and
starts with an empty reassembly buffer. Retry count is 1–5; per-attempt timeout
is 1–120000 milliseconds (default 30000). Use a longer timeout for large bundles;
the server paces fragments at approximately one millisecond per fragment.

## Shared Network client API

`Network` supports the provisioning opcode directly, in addition to the
standalone synchronous `network::provisioning::Provisioning::fetch()` helper. The
host, bridge, and patch use `Provisioning::loadStartup()`, which calls `fetch()`
and composes the configuration before their operational startup.

For an explicit asynchronous transaction:

1. Configure and enable the network, then call `open()` to resolve the traffic endpoint.
2. Install `setProvisioningResponseCallback()`.
3. Call `writeProvisioningRequest(peerType, timeoutMs)`.
4. Continue calling `clock(elapsedMs)` on the same thread until completion.

The request goes to traffic port plus one, using the existing socket and any
configured transport encryption. It may run before login (`WAITING_CONNECT`) or
after registration (`RUNNING`). Before login, the method opens the socket and
pauses normal registration while the transaction is pending. Established peers
continue clocking heartbeat timers while provisioning fragments arrive. Calls
in other handshake states, overlapping requests, invalid timeout bounds, and
traffic port 65535 are rejected without starting a transaction.

The callback receives an authenticated `Bundle` and an empty error string, or a
nonempty local error string with an unused bundle. Inspect `Bundle.status` even
when the error is empty. References are valid only during the callback; copy the
bundle if it must outlive the callback. Transaction state is cleared before
notification so the callback may initiate another request. Keep the `Network`
instance alive until `clock()` returns.

`hasPendingProvisioning()` reports outstanding work. `cancelProvisioning()`,
`close()`, `open()`, and `enable(false)` discard incomplete fragments and invalidate
the nonce without invoking callbacks. A timeout or malformed matching response
clears the transaction and reports an error once. Wrong streams, wrong source
endpoints, and unsolicited replies are ignored. Retries are explicit: call the
request method again to create a fresh challenge and stream. Normal registration
can resume on a subsequent clock tick after a pre-login transaction finishes or
is cancelled; application integration must decide whether configuration is usable
before permitting that continuation.

This API does not write files, update lookups, or apply operational configuration.

## Wire contract

All multibyte integers are unsigned, big-endian. Reserved bytes must be zero.
The RTP/FNE frame peer ID must equal the authenticated request peer ID. Stream
IDs must be nonzero and are echoed in every response fragment. The response FNE
frame peer ID is the destination peer; RTP SSRC is the responding FNE identity.

Request (`64` bytes):

| Offset | Length | Meaning |
| --- | --- | --- |
| 0 | 4 | ASCII `PRQ1` |
| 4 | 1 | Version `1` |
| 5 | 1 | Peer type: host `1`, bridge `2`, patch `3` |
| 6 | 2 | Reserved |
| 8 | 4 | Peer ID |
| 12 | 16 | Fresh random nonce |
| 28 | 4 | Unix timestamp in seconds |
| 32 | 32 | HMAC-SHA256 of bytes 0–31 |

Reassembled response:

| Offset | Length | Meaning |
| --- | --- | --- |
| 0 | 4 | ASCII `PRB1` |
| 4 | 1 | Version `1` |
| 5 | 1 | Requested peer type |
| 6 | 1 | Status |
| 7 | 1 | Reserved |
| 8 | 4 | Peer ID |
| 12 | 16 | Echoed nonce |
| 28 | 4 | Configuration YAML length, bytes |
| 32 | 4 | Identifier-table length, bytes |
| 36 | variable | Configuration bytes, followed by identifier-table bytes |
| final 32 | 32 | HMAC-SHA256 of all preceding response bytes |

The complete envelope cannot exceed 8 MiB, matching `PacketBuffer`'s original
and compressed size limits. Individual assets have no terminator or filename in
the envelope. The lengths must consume the entire response exactly.

Statuses: `0` complete bundle, `1` unassigned, `2` incompatible executable
profile, `3` unavailable/corrupt configuration. Non-bundle statuses contain no
assets. Every successful request returns the current complete configuration;
there are no revision fields or unchanged responses.

## Ownership and validation

The locally owned network fields are `address`, `port`, `local`, `id`,
`password`, `encrypted`, and `presharedKey`. Managed YAML may contain these fields;
validation accepts them, but `network::provisioning::Provisioning::compose()` removes
all of them before applying the locally supplied values. Optional fields omitted
from the local bootstrap remain absent and use the application's existing defaults;
they never inherit managed connection settings. Other configuration settings are
centrally owned in this version.

Managed YAML must contain `system` and `network` mappings and explicitly set
`network.remoteProvision: true`. Host configurations must also set
`network.updateLookups: true`; validation and composition enforce this host option.
Bridge and patch have no `updateLookups` YAML option: their network clients already
enable lookup updates in code. Provisioning does not require that key for these
peers and removes it during composition if supplied. Existing RID/TGID distribution
is unchanged by this implementation.

Hosts require a nonempty, independently assigned identifier table. Bridge and
patch bundles must omit that asset. The table uses the existing five-column CSV
format: identifier, base frequency in Hz, channel spacing in kHz, transmit offset
in MHz, and bandwidth in kHz. Structural validation rejects malformed/nonfinite
numbers, duplicate identifiers, invalid field counts, and out-of-range basic
fields. Comments, blank lines, CRLF line endings, and the optional trailing comma used
by `configs/iden_table.example.dat` are supported. Zero spacing retains the existing
loader's interpretation. Identifier values are byte-sized; application-specific
protocol restrictions remain the responsibility of the executable's validator.

The host YAML may contain `system.iden_table.file`; its managed value is ignored.
`network::provisioning::Provisioning::compose()` takes an explicit locally selected
identifier path and replaces the managed value with it. The helper never writes assets
or accepts a remote output filename. File-based callers must stage the table there.
The integrated host uses the local marker `FNE-provisioned` instead of a disk path
and supplies the authenticated table bytes directly to its lookup instance, with
file reloads disabled. Other callers may continue to use a real local path.

These are envelope, ownership, and structural checks, not complete application
configuration or RF validation. Existing executable checks, including network ID
restrictions and hardware constraints, must still run before activation. No
restriction in an existing executable is bypassed by this layer.

## FNE directory storage

Set `master.provisioning.enable` to `true` to allow provisioning requests; its
default is `false`. Set `master.provisioning.filePath` to an existing private
directory readable by the FNE service account. Its default is `.`, meaning the
FNE working directory. The path alone does not enable provisioning. Restart the
FNE after changing either setting. Both settings are loaded by
`TrafficNetwork::setOptions()` and reported at startup under Provisioning Parameters.
Provisioning request logs include the source endpoint and stream, peer-list match or
rejection, authentication/validation failures, missing or invalid configuration,
and response encoding/transmission results. Logs omit credentials and asset contents. The FNE only reads this directory; it does not
create, edit, or publish configurations and exposes no publication REST endpoint.
A later `dvmfnemgmt` implementation will maintain the files directly.

The layout for each managed peer is:

```text
<filePath>/
    1234/
        config.yml
        iden_table.dat          # hosts only
    1235/
        config.yml              # bridge or patch
```

No manifest, active pointer, or revision directories are required or read.
`config.yml` contains the managed operational YAML described in the ownership
section. Hosts require their own `iden_table.dat`; bridge and patch directories
must omit it. The authenticated request supplies the executable type used for
validation. Without a manifest, the FNE does not separately bind a directory to
a bridge or patch type; management must supply configuration for the intended
executable. Ownership and asset validation still apply before serving a bundle.
A missing `config.yml` means the peer is unassigned; unreadable, empty, oversized,
or invalid assets fail closed.

The FNE reads the current files on each request. Replacing them takes effect on
the next request without an FNE reload or restart. It never writes configurations,
creates backups, or selects historical versions. Backup revisions and restoration
belong to the future `dvmfnemgmt` implementation, which will maintain the current
files at these paths.

Directory ownership and permissions supply storage authenticity. Configuration
files may contain secrets; restrict directory access to the FNE and management
accounts. Writers should replace individual files atomically and coordinate YAML
and identifier-table changes: this layout provides no atomic multi-file snapshot.
Permissions, synchronization, backups, and cleanup belong to the management tool.
The FNE-specific storage setting is documented in
`configs/fne-config.example.yml`; the current `dvmcfggen` generates host
configurations and has no FNE storage generator.

## Verification

Provisioning tests use `[provisioning]`; existing fragmentation tests use
`[packetbuffer]`. The loopback integration tests exercise requests without normal
registration, complete responses, invalid executable profiles, unassigned
and unknown peers, and invalid credentials. Startup tests also cover all three executable types,
transport encryption (including legacy keys), non-bundle refusal, local ownership,
port bounds, disabled provisioning, and independent in-memory identifier tables.
Build with six parallel jobs.

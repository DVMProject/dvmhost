# Remote provisioning protocol, version 1

This implementation supplies the common bootstrap client, bundle codec and
ownership checks, FNE metadata handler, and FNE configuration storage. Host,
bridge, and patch startup integration is a subsequent change. Setting
`remoteProvision` in those executables alone does not yet invoke this client.
Normal RPTL/RPTK/RPTC registration is unchanged.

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
revision, status, and asset bytes. This prevents acceptance of an old response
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
standalone synchronous `network::provisioning::Provisioning::fetch()` helper. Application startup still
needs a separate integration change to invoke either API.

For an explicit asynchronous transaction:

1. Configure and enable the network, then call `open()` to resolve the traffic endpoint.
2. Install `setProvisioningResponseCallback()`.
3. Call `writeProvisioningRequest(peerType, cachedRevision, timeoutMs)`.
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

Request (`68` bytes):

| Offset | Length | Meaning |
| --- | --- | --- |
| 0 | 4 | ASCII `PRQ1` |
| 4 | 1 | Version `1` |
| 5 | 1 | Peer type: host `1`, bridge `2`, patch `3` |
| 6 | 2 | Reserved |
| 8 | 4 | Peer ID |
| 12 | 4 | Cached revision, zero requests a complete bundle |
| 16 | 16 | Fresh random nonce |
| 32 | 4 | Unix timestamp in seconds |
| 36 | 32 | HMAC-SHA256 of bytes 0–35 |

Reassembled response:

| Offset | Length | Meaning |
| --- | --- | --- |
| 0 | 4 | ASCII `PRB1` |
| 4 | 1 | Version `1` |
| 5 | 1 | Requested peer type |
| 6 | 1 | Status |
| 7 | 1 | Reserved |
| 8 | 4 | Peer ID |
| 12 | 4 | Publication revision |
| 16 | 16 | Echoed nonce |
| 32 | 4 | Configuration YAML length, bytes |
| 36 | 4 | Identifier-table length, bytes |
| 40 | variable | Configuration bytes, followed by identifier-table bytes |
| final 32 | 32 | HMAC-SHA256 of all preceding response bytes |

The complete envelope cannot exceed 8 MiB, matching `PacketBuffer`'s original
and compressed size limits. Individual assets have no terminator or filename in
the envelope. The lengths must consume the entire response exactly.

Statuses: `0` complete bundle, `1` unchanged, `2` unassigned, `3` incompatible
peer type, `4` unavailable/corrupt publication. Non-bundle statuses contain no
assets. Bundle and unchanged revisions must be nonzero. Unchanged is accepted
only for the exact nonzero cached revision requested. Callers must request
revision zero whenever they have no complete usable cached bundle.

## Ownership and validation

The locally owned network fields are `address`, `port`, `local`, `id`,
`password`, `encrypted`, and `presharedKey`. Managed YAML must omit these fields.
`network::provisioning::Provisioning::compose()` copies their locally supplied values onto a validated managed YAML
node. Other configuration settings are centrally owned in this version.

Managed YAML must contain `system` and `network` mappings and explicitly set both
`network.remoteProvision` and `network.updateLookups` to `true`. The FNE
rejects configurations that disable either; the composition helper also enforces
them. Existing RID/TGID distribution is unchanged by this implementation.

Hosts require a nonempty, independently assigned identifier table. Bridge and
patch bundles must omit that asset. The table uses the existing five-column CSV
format: identifier, base frequency in Hz, channel spacing in kHz, transmit offset
in MHz, and bandwidth in kHz. Structural validation rejects malformed/nonfinite
numbers, duplicate identifiers, invalid field counts, and out-of-range basic
fields. Comments and blank lines are supported. Zero spacing retains the existing
loader's interpretation. Identifier values are byte-sized; application-specific
protocol restrictions remain the responsibility of the executable's validator.

The host YAML must omit `system.iden_table.file`. `network::provisioning::Provisioning::compose()` takes an explicit
locally selected identifier path and injects it. The helper never writes assets
or accepts a remote output filename. The caller must stage the identifier table
at that path before starting application initialization.

These are envelope, ownership, and structural checks, not complete application
configuration or RF validation. Existing executable checks, including network ID
restrictions and hardware constraints, must still run before activation. No
restriction in an existing executable is bypassed by this layer.

## FNE directory storage

Set `master.provisioning.enable` to `true` to allow provisioning requests; its
default is `false`. Set `master.provisioning.filePath` to an existing private
directory readable by the FNE service account. Its default is `.`, meaning the
FNE working directory. The path alone does not enable provisioning. Restart the
FNE after changing either setting. The FNE only reads this directory; it does not
create, edit, or publish configurations and exposes no publication REST endpoint.
A later `dvmfnemgmt` implementation will maintain the files directly.

The layout for each managed peer is:

```text
<filePath>/
    1234/
        active                  # ASCII decimal revision plus optional newline
        1/
            manifest.yml
            config.yml
            iden_table.dat      # hosts only
        2/
            manifest.yml
            config.yml
            iden_table.dat
```

A revision's `manifest.yml` contains these fields:

| Field | Value |
| --- | --- |
| `version` | `1` |
| `peerId` | Decimal peer ID matching its parent directory |
| `revision` | Nonzero decimal revision matching its directory |
| `peerType` | `host`, `bridge`, or `patch` |

`config.yml` contains the managed operational YAML described in the ownership
section. Hosts require their own `iden_table.dat`. The FNE assembles both assets
into one authenticated response bundle. Manifest identity, type, and revision
are checked before serving any assets. An absent `active` pointer means the peer
is unassigned; invalid pointers, manifests, or assets fail closed.

The external writer must finish a new revision directory before selecting it:
write and flush the complete manifest, YAML, and identifier table; then atomically
replace `active` with a file containing the new revision. Published revision
directories must remain immutable. The FNE reads `active` once and pins all asset
reads to that revision, so switching the pointer cannot mix revisions. Staging an
incomplete directory without selecting it does not affect an existing assignment.

Use a new revision when editing configuration. Retain old directories until
in-flight readers finish. Rollback can select a retained revision, or copy its
contents into a new revision. Any content change must use a different revision
number so peers can reliably use unchanged responses. The FNE reloads storage
on each request; no FNE reload or restart is needed after a revision switch.

Directory ownership and permissions supply storage authenticity. Configuration
files may contain secrets; restrict directory access to the FNE and management
accounts. File permissions, atomic replacement, synchronization between external
writers, revision allocation, cleanup, and backups belong to the management tool.
The FNE-specific storage setting is documented in
`configs/fne-config.example.yml`; the current `dvmcfggen` generates host
configurations and has no FNE storage generator.

## Verification

Provisioning tests use `[provisioning]`; existing fragmentation tests use
`[packetbuffer]`. The loopback integration tests exercise requests without normal
registration, complete/unchanged responses, wrong executable types, unassigned
and unknown peers, and invalid credentials. Build with six parallel jobs.

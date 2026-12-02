# Digital Voice Modem

## Technical Note

### SysView WebSocket Output

Document Identifier: TN.1102

Version: 1.0

Date: December 2, 2026

Author: AI Assistant (based on source code analysis)

Editors: Not assigned

Contributors: Not assigned

Abstract: Describes the JSON messages emitted by SysView's native WebSocket
server, including peer status, call events, decoded control messages, lookup
data, delivery behavior, and limitations relevant to monitoring clients.

Status: Draft

AI WARNING: This document was mainly generated using AI assistance. As such, there is the possibility of some error or inconsistency. Examples in Section 13 are *strictly* examples only for how the API *could* be used.

## Contents

1. [Introduction](#1-introduction)
2. [Connection and transport](#2-connection-and-transport)
3. [Message inventory and common conventions](#3-message-inventory-and-common-conventions)
4. [Logs, peer status, and inventories](#4-logs-peer-status-and-inventories)
5. [Call events](#5-call-events)
6. [Decoded control events](#6-decoded-control-events)
7. [Lookup-list output and its current envelope limitation](#7-lookup-list-output-and-its-current-envelope-limitation)
8. [Consumer behavior and operational boundaries](#8-consumer-behavior-and-operational-boundaries)
9. [Source references](#9-source-references)

## 1. Introduction

This note documents the output implemented in `src/sysview/HostWS.cpp`,
`src/sysview/SysViewMain.cpp`, and `src/sysview/network/PeerNetwork.cpp`, reviewed
against source revision `7c5bb676`. Examples illustrate JSON structure and use
fictional identifiers; they are not captured RF messages or protocol test vectors.

The interface described here is SysView's **native** WebSocket feed. A management
application can relay, sanitize, rename, or supplement these messages. Messages
such as `topology_snapshot`, `topology_channels`, `topology_state`, and
`system_watch_snapshot` belong to those applications and are not native SysView
output.

The source is authoritative where this draft and a deployed version differ.
There is no WebSocket schema version negotiation. In particular, older SysView
builds may omit `peerId` from call events.

## 2. Connection and transport

### 2.1 Starting the server

SysView's `-ws` option selects WebSocket mode. For example, using an existing
configuration file:

```sh
sysview -ws -f -c /path/to/fne-sysview.yml
```

`-f` selects foreground operation. WebSocket support must be compiled in;
`NO_WEBSOCKETS` builds do not expose this interface.

The listener uses `websocket.port`, defaulting to TCP port **8443**, and binds an
IPv4 listener. A typical direct connection URL is:

```text
ws://127.0.0.1:8443/
```

Despite the default port number, the native server uses WebSocket++'s **non-TLS**
ASIO configuration. It does not provide native `wss://` service. TLS termination
and access control, where needed, must be supplied outside this listener. The
server does not implement application authentication, Origin validation, a
required subprotocol, or a dedicated URL-path check.

`websocket.debug` enables WebSocket++ access logging. The `fne.restAddress`,
`fne.restPort`, `fne.restPassword`, and `fne.restSsl` settings govern SysView's
upstream REST queries; they do not authenticate or enable TLS on the WebSocket
listener itself.

### 2.2 Framing and client input

Each application message is a WebSocket **text message** containing one serialized
JSON object. Parse the complete WebSocket message as JSON; do not split it on
newlines. A log payload can contain multiple lines and escaped newline characters.

SysView broadcasts to all connected clients. There are no per-client subscriptions
or filters. The application message handler for client input is empty: sending
JSON does not request a snapshot, execute a command, or produce an application
acknowledgment. WebSocket control frames are separate from this JSON interface.

### 2.3 Delivery and timing

Opening a connection only registers the client. It does **not** send an immediate
inventory, active-call seed, lookup dump, welcome message, or replay.

| Output | Scheduling in the current implementation |
| --- | --- |
| `log` | When accumulated log text is available during the main loop. |
| `peer_status` | Approximately every 175 ms, one message for each cached peer. |
| `peer_list` | Approximately every 10 seconds, following a successful FNE REST query. |
| `aff_list` | Approximately every 10 seconds, following a successful FNE REST query. |
| Talkgroup lookup array | Approximately every 30 seconds. See Section 7 for its missing discriminator. |
| Radio lookup array | Approximately every 30 seconds. See Section 7 for its missing discriminator. |
| `net_event` | When the network processing code emits an event. |

These are scheduling intervals, not delivery deadlines. The periodic timers are
clocked only while clients are connected, retain their shared timing across
connections, and are not restarted individually for a newly connected client.
REST calls and processing delays can extend the observed interval.

There is no application sequence number, timestamp, replay cursor, delivery
acknowledgment, or cross-message transaction boundary. A peer list, peer status,
and call event need not describe the same instant. Reconnection does not recover
missed call events. The feed is not a durable audit or metrics stream.

## 3. Message inventory and common conventions

Most messages use this envelope:

```json
{
  "type": "net_event",
  "payload": {}
}
```

| Outer `type` | `payload` JSON type | Meaning |
| --- | --- | --- |
| `log` | String | Accumulated log text. |
| `peer_status` | Object | A peer's forwarded status object; outer `peerId` is also present. |
| `peer_list` | Object | Complete response to FNE `GET /peer/query`. |
| `aff_list` | Object | Complete response to FNE `GET /report-affiliations`. |
| `net_event` | Object | Event selected by the inner `payload.type`. |
| **Absent** | Array | Talkgroup or radio lookup output; see Section 7. |

Field names and type strings are case-sensitive. IDs, opcodes, durations, and
channel numbers are JSON numbers, not hexadecimal strings. Protocol flag values
documented as booleans are JSON booleans. The `data` field in decoded control
events is an exception: it is a hexadecimal string.

Unsigned widths below describe the C++ producer types, not binary fields on the
WebSocket connection. Numeric peer IDs and stream IDs are unsigned 32-bit values.
Use numeric IDs for identity and correlation; aliases and descriptions are display
text and can change with lookup contents. Ignore unknown fields and unsupported
message types so additive changes do not break the client.

## 4. Logs, peer status, and inventories

### 4.1 `log`

```json
{
  "type": "log",
  "payload": "Example diagnostic line\r\nAnother diagnostic line\r\n"
}
```

The payload is an accumulated text chunk, not one structured log record. It can
include locally generated logs and peer activity text processed by SysView.
Individual log lines may contain their own timestamps, but the envelope has none.
Text accumulated with no connected clients is cleared rather than replayed.

### 4.2 `peer_status`

```json
{
  "type": "peer_status",
  "peerId": 9000101,
  "payload": {
    "peerId": 9000101,
    "state": 2,
    "tx": true,
    "channelId": 1,
    "channelNo": 101,
    "lastSrcId": 12345,
    "lastDstId": 2401
  }
}
```

This example is a subset of a host status object. SysView parses incoming status
transfer JSON, caches the object, and forwards it without imposing a universal
host-status schema. The outer `peerId` is the payload's `peerId` when provided,
otherwise the peer ID supplied to the transfer handler. It identifies the peer
whose status is being reported, not necessarily a call's origin.

Common fields produced by `Host::getStatus()` include:

| Payload field | Type | Meaning |
| --- | --- | --- |
| `peerId` | Unsigned 32-bit integer | Reporting host's configured network ID. |
| `state` | Integer | Host/modem state; interpret using the reporting host version. |
| `tx` | Boolean | Reporting host's modem transmit state. |
| `lastSrcId`, `lastDstId` | Unsigned 32-bit integers | Last source/destination; these are not independently proof of an active call. |
| `channelId`, `channelNo` | Integers | Configured channel identifiers. |
| `sysId`, `siteId`, `p25RfssId`, `p25NetId`, `p25NAC` | Integers | System, site, and P25 identifiers. |
| `isTxCW`, `fixedMode` | Booleans | CW transmit and fixed-mode flags. |
| `dmrTSCCEnable`, `dmrCC` | Booleans | DMR control data and control-channel flags. |
| `p25CtrlEnable`, `p25CC` | Booleans | P25 control data and control-channel flags. |
| `nxdnCtrlEnable`, `nxdnCC` | Booleans | NXDN control data and control-channel flags. |
| `vcChannels` | Array of objects | Voice-channel status associated with a control host, when available. |

Voice-channel entries can contain `peerId`, `channelId`, `channelNo`, `tx`,
`lastSrcId`, `lastDstId`, and `grantElapsedTime`. Other host information, including
modem details, can also be present. Refer to `Host::getStatus()` and the
[DVMHost REST API technical note](TN.1101%20-%20DVMHost%20REST%20API%20Documentation.md)
for the producer's larger status schema. Other reporting implementations can
supply different fields.

Each received peer status refreshes its **10-second** expiry timer. SysView
repeats cached objects at the status broadcast interval, even if they have not
changed. Expired entries are silently removed; no deletion or tombstone message
is emitted. Clients need their own freshness and inventory reconciliation policy.

### 4.3 `peer_list`

The payload is the FNE REST response object, not the peer array alone:

```json
{
  "type": "peer_list",
  "payload": {
    "status": 200,
    "peers": []
  }
}
```

SysView obtains it from `GET /peer/query`. Locally constructed peer entries include
`peerId`, `address`, `port`, `connected`, `connectionState`, `pingsReceived`,
`lastPing`, `controlChannel`, `config`, and `voiceChannels`. The FNE can also append
replicated peer objects. Treat the FNE's response schema as authoritative; SysView
does not normalize all entries to a smaller schema.

This is a periodic inventory, not a connect/disconnect event stream. A failed REST
query does not produce an empty replacement inventory or a dedicated WebSocket
error response; SysView logs the failure and omits that update.

### 4.4 `aff_list`

```json
{
  "type": "aff_list",
  "payload": {
    "status": 200,
    "totalAffiliations": 1,
    "affiliations": [
      {
        "peerId": 9000101,
        "affiliations": [
          {"srcId": 12345, "dstId": 2401}
        ]
      }
    ]
  }
}
```

The payload is passed through from `GET /report-affiliations`. Each outer entry
associates a peer with its radio-to-talkgroup affiliation pairs. In the current
FNE implementation, `totalAffiliations` increments once per included peer
affiliation lookup, **not once per inner radio/TG pair**. Do not use it as a sum
of those pairs.

An affiliation is registration/routing information, not an active-call grant or
proof that the radio is currently transmitting. REST failures omit the update,
as with `peer_list`. See the [FNE REST API technical note](TN.1100%20-%20FNE%20REST%20API%20Documentation.md)
for upstream endpoint details.

## 5. Call events

### 5.1 Envelope and fields

Call events use outer `type: "net_event"` and inner `type: "call_start"` or
`type: "call_end"`.

```json
{
  "type": "net_event",
  "payload": {
    "type": "call_start",
    "mode": "p25",
    "slot": 0,
    "srcId": 12345,
    "srcStr": "Example radio",
    "dstId": 2401,
    "dstStr": "Example talkgroup",
    "streamId": 123456789,
    "peerId": 9000101
  }
}
```

```json
{
  "type": "net_event",
  "payload": {
    "type": "call_end",
    "mode": "p25",
    "slot": 0,
    "srcId": 12345,
    "srcStr": "Example radio",
    "dstId": 2401,
    "dstStr": "Example talkgroup",
    "streamId": 123456789,
    "peerId": 9000101,
    "duration": 7
  }
}
```

| Field | Producer type | Meaning |
| --- | --- | --- |
| `type` | String | `call_start` or `call_end`. |
| `mode` | String | `dmr`, `p25`, `nxdn`, or `analog`. |
| `slot` | Unsigned 8-bit integer | DMR slot 1 or 2; zero for the other emitted modes. |
| `srcId` | Unsigned 32-bit integer | Source radio ID from the protocol payload. |
| `srcStr` | String | Source display text resolved by the RID lookup and reserved-ID handling. |
| `dstId` | Unsigned 32-bit integer | Destination ID from the protocol payload. |
| `dstStr` | String | Destination display text resolved by the talkgroup lookup. |
| `streamId` | Unsigned 32-bit integer | Stream ID captured with the received frame and saved in call state. |
| `peerId` | Unsigned 32-bit integer | Forwarded RTP SSRC captured at call start; zero means unknown. |
| `duration` | Unsigned 64-bit integer | End events only: elapsed time in whole seconds, truncated from milliseconds. A short call can report zero. |

`srcStr` and `dstStr` can be `UNK` when no lookup matches. The destination string
uses the talkgroup lookup even for traffic whose destination represents a unit.
The event does not include a `group` flag, encryption fields, a source FNE field,
or a wall-clock start/end timestamp. Do not infer those attributes from an alias.

### 5.2 Origin identity

The call `peerId` is the **forwarded RTP SSRC**, not the FNE transport header's
destination peer ID and not SysView's own configured peer ID. SysView queues each
accepted frame with its stream ID and SSRC, then saves both in the call state.
The end event reuses that saved origin and stream ID.

An FNE can mask outbound SSRCs with its own ID. In that case the event identifies
the masking FNE, and SysView cannot reconstruct the hidden originating peer from
the received packet. A zero SSRC remains `peerId: 0`; it is not replaced with a
guessed origin. A nonzero origin may legitimately be absent from the local peer
inventory because it belongs to another part of the network.

Older builds can omit the field entirely. Treat absent and zero origins as
unknown, and keep them distinct from the status-reporting peer ID in Section 4.2.

### 5.3 When events are emitted

| Mode | Start detection | End detection |
| --- | --- | --- |
| DMR | Voice LC header for a destination/slot not already tracked. | Terminator with LC for the tracked destination/slot. |
| P25 | A new destination on a frame that is neither TSDU/PDU nor TDU/TDULC. | TDU or TDULC for the tracked destination. |
| NXDN | New destination on RTCH voice call, data call header, or data call data. | RTCH TX release or extended TX release. |
| Analog | Voice-start frame for a new destination. | TX-release frame for the tracked destination. |

These are SysView's detection rules, not a promise that every event represents a
voice call or an accepted FNE grant. The current emitter does not produce a
separate P25 Phase 2 call-event mode.

### 5.4 Correlation and limitations

For consumer-side stream correlation, retain protocol mode, slot, peer ID, and
stream ID together; do not collapse distinct P25 and analog streams merely
because their radio and destination IDs match. Start/end IDs must still be
handled defensively when consuming older or incomplete output.

The current producer stores call state primarily by destination ID per protocol.
DMR lookup checks the slot, but its map storage is still keyed by destination ID.
Consequently, concurrent calls to the same destination do not have guaranteed
independent producer state, including the same TG used on both DMR slots. A
composite key in the consumer cannot restore events the producer did not emit.

Call ends depend on observing termination frames. There is no guaranteed
synthetic end event on timeout, transport disconnect, or a client reconnect, and
no initial active-call snapshot. A consumer that only adds starts and removes
ends can retain stale entries. SysView's per-protocol metadata queues are bounded
at 128 frames; an invalid or excess incoming frame is dropped with a log warning,
not a dedicated WebSocket gap notification.

### 5.5 Calls, talkgroups, and grants

An active stream count is different from a unique TG count. Separate P25 and
analog streams for one granted TG can legitimately mean **2 CALLS / 1 TG**.
Repeated control messages and a grant-demand event are not additional call starts.

The native feed has no grant-list message. Obtain current grants from the FNE
`GET /report-grants` endpoint when a view needs to restrict routes or TG counts to
granted traffic. Use `peerId`, source ID, destination ID, and any available
mode/slot information to reconcile the streams with grants. A grant inventory and
SysView events have different update timing and are not an atomic snapshot.

## 6. Decoded control events

All events in this section use the `net_event` envelope. Their inner type
identifies the control protocol. They do **not** currently carry the call-event
fields `peerId`, `streamId`, or `mode` simply because call events now do.

### 6.1 Common control fields

| Field | Type | Meaning |
| --- | --- | --- |
| `type` | String | `csbk`, `tsbk`, or `rcch`. |
| `opcode` | Unsigned 8-bit integer | Decoded control opcode/message type. |
| `desc` | String | Decoder's human-readable description; not a stable machine discriminator. |
| `data` | String | Lowercase hexadecimal decoded block bytes, two characters per byte, no spaces or `0x` prefix. |
| `srcId`, `dstId` | Unsigned 32-bit integers | Present where described below; taken from the enclosing network message. |
| `srcStr`, `dstStr` | Strings | Resolved display text, when the corresponding IDs are emitted. |

The `data` field contains a decoded control block, not an entire UDP/RTP packet,
audio payload, or RF frame. It is not a standards conformance test vector.
Unsupported/undecodable traffic and some opcode branches produce no event.

### 6.2 DMR `csbk`

Ordinary emitted CSBK events contain the common fields plus DMR `slot` (1 or 2),
`srcId`, `srcStr`, `dstId`, and `dstStr`. `data` contains 12 decoded bytes,
represented by 24 hexadecimal characters.

The `BROADCAST` / `ANN_WD_TSCC` branch instead emits `sysId` (unsigned 32-bit) and
`chNo` (unsigned 16-bit), without the source/destination fields. Other broadcast
announcement subtypes do not emit a CSBK event in the current switch branch.

### 6.3 P25 `tsbk`

Ordinary TSDU-derived events contain `type`, `opcode`, `desc`, and `data`, with
12 decoded bytes represented by 24 hexadecimal characters. Additional fields
depend on the decoded opcode:

| Opcode branch | Additional emitted fields |
| --- | --- |
| `IOSP_GRP_VCH`, `IOSP_UU_VCH` | `emerg`, `encry`, `prio`, `chId`, `chNo`, and source/destination IDs and strings. |
| `IOSP_UU_ANS` | `response` and source/destination IDs and strings; emitted only when the response is greater than zero. |
| `IOSP_STS_UPDT` | `status` and source/destination IDs and strings. |
| `IOSP_MSG_UPDT` | `message` and source/destination IDs and strings. |
| `IOSP_RAD_MON`, `IOSP_CALL_ALRT` | Source/destination IDs and strings. |
| `IOSP_ACK_RSP` | `service` and source/destination IDs and strings. |
| `IOSP_EXT_FNCT` | `service`, `arg`, `dstId`, `dstStr`; no `srcId`/`srcStr` in this branch. |
| `OSP_DENY_RSP` | Non-emergency branch: `reason` and source/destination IDs and strings. The alternate emergency branch emits only source/destination IDs and strings beyond the common fields. |
| `IOSP_GRP_AFF` | `anncId`, `response`, and source/destination IDs and strings. |
| `OSP_U_DEREG_ACK` | `srcId`, `srcStr`; no destination fields. |
| `OSP_LOC_REG_RSP` | Source/destination IDs and strings. |
| `OSP_ADJ_STS_BCAST` | `sysId`, `rfssId`, `siteId`, `chId`, `chNo`, `svcClass`; no source/destination fields. |
| Default decoded branch | Source/destination IDs and strings. |

`emerg` and `encry` are booleans. `prio`, `response`, `service`, `reason`,
`rfssId`, `siteId`, and `svcClass` are emitted as unsigned 8-bit integers;
`status` and `message` as unsigned 16-bit integers; `arg`, `anncId`, and `sysId`
as unsigned 32-bit integers. Voice-grant `chId` is emitted as unsigned 32-bit;
adjacent-site `chId` as unsigned 8-bit. `chNo` is emitted as unsigned 32-bit.
The `arg` value in the extended-function branch comes from the enclosing
message's source-ID field; it is not separately labeled as a source radio.

A P25 TDU with the grant-demand control flag generates a **synthetic** group or
unit voice-channel `tsbk` event. Its description has ` Demand` appended; the
constructed channel ID and number are zero, priority is set to 4, and `data` is
the generated encoded block. This is a demand indication, not a confirmed grant
and not a `call_start` event.

### 6.4 NXDN `rcch`

For successfully decoded RCCH traffic, SysView emits the common fields plus
`srcId`, `srcStr`, `dstId`, and `dstStr`. `opcode` is the RCCH message type.
`data` contains 18 decoded bytes, represented by 36 hexadecimal characters.
This event does not contain a DMR slot, SSRC, or transport stream identifier.

## 7. Lookup-list output and its current envelope limitation

The implementation constructs local strings named `tg_data` and `rid_data` but
does **not** assign them to `wsObj["type"]` before sending. Therefore the actual
wire messages are payload-only objects:

```json
{
  "payload": []
}
```

Do not document or depend on an outer `type: "tg_data"` or `type: "rid_data"`
for this source version. A future producer may add those discriminators. For
nonempty arrays, consumers can distinguish the entry shapes below; an empty
array is ambiguous and cannot safely clear one particular lookup table.

### 7.1 Talkgroup entries

```json
{
  "payload": [
    {
      "name": "Example talkgroup",
      "alias": "EXAMPLE",
      "invalid": false,
      "source": {"tgid": 2401, "slot": 1},
      "config": {
        "active": true,
        "affiliated": false,
        "parrot": false,
        "inclusion": [],
        "exclusion": [],
        "rewrite": [{"peerid": 9000101, "tgid": 3401, "slot": 1}],
        "always": [],
        "preferred": []
      }
    }
  ]
}
```

| Field | Type | Meaning |
| --- | --- | --- |
| `name`, `alias` | Strings | Rule name and name alias. |
| `invalid` | Boolean | Lookup entry's invalid flag. |
| `source.tgid` | Unsigned 32-bit integer | Rule source talkgroup. |
| `source.slot` | Unsigned 8-bit integer | Rule source slot. |
| `config.active`, `config.affiliated`, `config.parrot` | Booleans | Talkgroup rule flags. |
| `config.inclusion`, `config.exclusion` | Arrays of numeric peer IDs | Inclusion/exclusion policy lists. |
| `config.always`, `config.preferred` | Arrays of numeric peer IDs | Always-send and preferred peer lists. |
| `config.rewrite` | Array of objects | Each entry has lowercase `peerid`, `tgid`, and `slot`. |

The field spelling `peerid` in rewrite entries is intentional documentation of
the emitted key; it is different from `peerId` elsewhere. Lookup output is rule
configuration, not a list of active or granted talkgroups. An unavailable/empty
lookup can result in an empty array.

### 7.2 Radio entries

```json
{
  "payload": [
    {"id": 12345, "enabled": true, "alias": "Example radio"}
  ]
}
```

Each entry contains `id` (unsigned 32-bit radio ID), `enabled` (boolean), and
`alias` (string). The current serializer does not include all possible radio
lookup policy fields. This is lookup configuration, not a registration or
active-radio inventory.

## 8. Consumer behavior and operational boundaries

Recommended consumer behavior:

1. Parse complete JSON text messages and dispatch on the outer `type`, then the
   inner `payload.type` for `net_event`. Handle untyped lookup arrays separately.
2. Accept additional fields, validate types before use, and treat display strings
   as untrusted text when inserting them into a web interface.
3. Track status freshness locally. Repeated cached status is not proof of a new
   upstream update; expired status has no tombstone event.
4. Separate stream identity, reporting-peer identity, grant state, and unique
   talkgroup counts. Do not substitute one for another.
5. After reconnecting, rebuild inventory from periodic data or explicit FNE REST
   queries. Do not assume the call-event stream reconstructs calls already active.
6. Reconcile with FNE grants and available channel state rather than retaining
   every unmatched start indefinitely. Treat an unavailable query differently
   from a successful empty list.

The native feed is not the management applications' public/sanitized topology
feed. It forwards FNE inventory objects, peer status, lookup policy, and log text.
Peer inventory includes endpoint addresses and configuration data. Do not assume
the WebSocket connection applies a public-data allowlist merely because a
management relay does. Use the native listener within an appropriate access
boundary.

This technical note documents existing behavior and limitations. It does not
introduce new wire fields, change lookup discriminators, add replay, repair call
state indexing, or change authentication or transport configuration.

## 9. Source references

- [`src/sysview/HostWS.h`](../src/sysview/HostWS.h): native non-TLS WebSocket server type.
- [`src/sysview/HostWS.cpp`](../src/sysview/HostWS.cpp): envelopes, scheduling, lookup serializers, listener, and client handlers.
- [`src/sysview/SysViewMain.cpp`](../src/sysview/SysViewMain.cpp): CLI mode, call-event emission, control-event branches, and call-state tracking.
- [`src/sysview/network/PeerNetwork.cpp`](../src/sysview/network/PeerNetwork.cpp): forwarded status cache and accepted-frame metadata capture.
- [`src/sysview/network/ReceivedFrameQueue.h`](../src/sysview/network/ReceivedFrameQueue.h): payload/SSRC/stream ownership and queue limits.
- [`src/common/network/Network.cpp`](../src/common/network/Network.cpp): FNE destination peer ID handling.
- [`src/fne/network/TrafficNetwork.cpp`](../src/fne/network/TrafficNetwork.cpp): forwarded SSRC masking and peer-inventory objects.
- [`src/fne/restapi/RESTAPI.cpp`](../src/fne/restapi/RESTAPI.cpp): forwarded peer/affiliation responses and grant endpoint.
- [`src/host/Host.cpp`](../src/host/Host.cpp): host status producer.
- [`src/common/Clock.cpp`](../src/common/Clock.cpp): millisecond elapsed-time calculation used for call duration.

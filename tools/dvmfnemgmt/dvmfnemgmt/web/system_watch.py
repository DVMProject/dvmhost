#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
#/**
#* Digital Voice Modem - FNE CLI/Web UI Management Platform
#* GPLv2 Open Source. Use is subject to license terms.
#* DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
#*
#*  Copyright (C) 2026 DVMProject Authors
#*
#*/
"""SysView websocket relay used by the browser System Watch page."""

from __future__ import annotations

import asyncio
import contextlib
import json
import time
from typing import Any, Optional

import websockets
from fastapi import WebSocket

from dvmfnemgmt.core.config import ConsoleConfig

STATE_DMR = 1
STATE_P25 = 2
STATE_NXDN = 3


def _safe_bool(value: Any) -> bool:
    return bool(value) if isinstance(value, bool) else False


def _safe_int(value: Any, default: int = 0) -> int:
    try:
        return int(value)
    except (TypeError, ValueError):
        return default


def _is_control_capable(payload: dict[str, Any]) -> bool:
    return any(
        _safe_bool(payload.get(flag))
        for flag in ("dmrTSCCEnable", "p25CtrlEnable", "nxdnCtrlEnable")
    )


def _mode_for_control_peer(payload: dict[str, Any]) -> int:
    if _safe_bool(payload.get("nxdnCtrlEnable")):
        return STATE_NXDN
    if _safe_bool(payload.get("p25CtrlEnable")):
        return STATE_P25
    return STATE_DMR


def _normalize_virtual_channel_payload(
    parent_payload: dict[str, Any],
    vc_payload: dict[str, Any],
) -> dict[str, Any]:
    normalized = dict(vc_payload)
    normalized["state"] = _mode_for_control_peer(parent_payload)
    normalized["vControl"] = True
    normalized["dmrTSCCEnable"] = False
    normalized["dmrCC"] = False
    normalized["p25CtrlEnable"] = False
    normalized["p25CC"] = False
    normalized["nxdnCtrlEnable"] = False
    normalized["nxdnCC"] = False
    return normalized


def _tile_entry(peer_id: int, unique_id: int, payload: dict[str, Any], last_seen: float) -> dict[str, Any]:
    return {
        "tileKey": f"{peer_id}:{unique_id}",
        "peerId": peer_id,
        "uniqueId": unique_id,
        "payload": payload,
        "lastSeen": last_seen,
    }


def _normalize_peer_tiles(peer_id: int, payload: dict[str, Any], last_seen: float) -> list[dict[str, Any]]:
    primary_channel_id = _safe_int(payload.get("channelId"))
    primary_channel_no = _safe_int(payload.get("channelNo"))

    tiles = [_tile_entry(peer_id, peer_id, dict(payload), last_seen)]
    vc_channels = payload.get("vcChannels")
    if not (_is_control_capable(payload) and isinstance(vc_channels, list)):
        return tiles

    sorted_channels = sorted(
        [entry for entry in vc_channels if isinstance(entry, dict)],
        key=lambda entry: (_safe_int(entry.get("channelId")), _safe_int(entry.get("channelNo"))),
    )

    for index, vc_payload in enumerate(sorted_channels):
        vc_channel_id = _safe_int(vc_payload.get("channelId"))
        vc_channel_no = _safe_int(vc_payload.get("channelNo"))

        # Match sysview: skip a vc entry when it duplicates the primary channel.
        if vc_channel_id == primary_channel_id and vc_channel_no == primary_channel_no:
            continue

        tiles.append(
            _tile_entry(
                peer_id,
                index,
                _normalize_virtual_channel_payload(payload, vc_payload),
                last_seen,
            )
        )

    return tiles


class SystemWatchBridge:
    """Fan out shared FNE topology snapshots and SysView peer updates."""

    def __init__(self, config: ConsoleConfig) -> None:
        self._config = config
        self._clients: set[WebSocket] = set()
        self._public_clients: set[WebSocket] = set()
        self._latest_tiles: dict[str, dict[str, Any]] = {}
        self._peer_tile_keys: dict[int, set[str]] = {}
        self._public_channel_updates: dict[int, dict[str, Any]] = {}
        self._public_flush_task: Optional[asyncio.Task] = None
        self._lock = asyncio.Lock()
        self._stop_event = asyncio.Event()
        self._task: Optional[asyncio.Task] = None
        self._topology_task: Optional[asyncio.Task] = None
        self._latest_topology_snapshot: Optional[dict[str, Any]] = None
        self._topology_sequence = 0

    def start(self) -> None:
        """Start the shared topology collector and configured SysView relay."""
        self._stop_event.clear()
        if self._topology_task is None or self._topology_task.done():
            self._topology_task = asyncio.create_task(self._run_topology_collector())
        if self._config.system_watch_enabled and self.url and (self._task is None or self._task.done()):
            self._stop_event.clear()
            self._task = asyncio.create_task(self._run())

    async def stop(self) -> None:
        """Stop the relay task and detach all browser subscribers."""
        self._stop_event.set()
        task = self._task
        if task is not None and not task.done():
            task.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await task
        self._task = None
        topology_task = self._topology_task
        if topology_task is not None and not topology_task.done():
            topology_task.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await topology_task
        self._topology_task = None
        flush_task = self._public_flush_task
        if flush_task is not None and not flush_task.done():
            flush_task.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await flush_task
        self._public_flush_task = None
        async with self._lock:
            self._clients.clear()
            self._public_clients.clear()
            self._public_channel_updates.clear()

    @property
    def url(self) -> str:
        if not self._config.system_watch_enabled:
            return ""
        return str(getattr(self._config, "sysview_websocket_url", "") or "").strip()

    @property
    def connection_state(self) -> str:
        task = self._task
        if not self.url:
            return "disabled"
        if task is None:
            return "idle"
        if task.done():
            return "stopped"
        return "running"

    async def add_client(self, websocket: WebSocket) -> None:
        """Register a browser websocket and send the current snapshot."""
        async with self._lock:
            self._clients.add(websocket)
        self.start()
        await websocket.send_text(json.dumps(self.snapshot_message(), separators=(",", ":")))

    async def remove_client(self, websocket: WebSocket) -> None:
        async with self._lock:
            self._clients.discard(websocket)

    async def add_public_client(self, websocket: WebSocket) -> None:
        """Register a public topology client and send its safe snapshot."""
        async with self._lock:
            self._public_clients.add(websocket)
        self.start()
        topology_state = self.connection_state
        await websocket.send_text(json.dumps({
            "type": "topology_state",
            "state": topology_state,
        }, separators=(",", ":")))
        if self._latest_topology_snapshot is not None:
            await websocket.send_text(json.dumps(
                {
                    "type": "topology_snapshot",
                    "sequence": self._topology_sequence,
                    "snapshot": self._latest_topology_snapshot,
                },
                separators=(",", ":"),
                default=str,
            ))
        public_snapshot = self._public_message(self.snapshot_message())
        if public_snapshot is not None:
            await websocket.send_text(json.dumps(public_snapshot, separators=(",", ":"), default=str))

    async def remove_public_client(self, websocket: WebSocket) -> None:
        """Remove a public topology client."""
        async with self._lock:
            self._public_clients.discard(websocket)

    async def _broadcast_public(self, message: dict[str, Any]) -> None:
        """Broadcast one already-sanitized message to public topology clients."""
        payload = json.dumps(message, separators=(",", ":"), default=str)
        async with self._lock:
            clients = list(self._public_clients)

        async def _send(client: WebSocket) -> Optional[WebSocket]:
            try:
                await asyncio.wait_for(client.send_text(payload), timeout=1.0)
                return None
            except Exception:
                return client

        results = await asyncio.gather(*[_send(client) for client in clients])
        stale = [client for client in results if client is not None]
        if stale:
            async with self._lock:
                for client in stale:
                    self._public_clients.discard(client)

    async def _run_topology_collector(self) -> None:
        """Collect shared FNE sections at their configured refresh rates."""
        from dvmfnemgmt.web.routes.stream import (
            _collect_topology_snapshot,
            _public_topology_snapshot,
        )

        previous_sections: dict[str, Any] = {}
        raw_snapshot: dict[str, Any] = {}
        delta_sections = {
            "peers", "spanningTree", "talkgroups", "affiliations", "sourcePeers",
        }
        refresh_groups = (
            (15.0, {"status", "peers", "stats", "affiliations", "grants"}),
            (60.0, {"spanningTree"}),
            (300.0, {"version", "talkgroups"}),
        )
        next_refresh = [0.0] * len(refresh_groups)
        while not self._stop_event.is_set():
            started_at = time.monotonic()
            retry_at: Optional[float] = None
            try:
                due_sections = set()
                due_groups = []
                for index, (_, sections) in enumerate(refresh_groups):
                    if started_at >= next_refresh[index]:
                        due_sections.update(sections)
                        due_groups.append(index)

                update = await _collect_topology_snapshot(
                    self._config,
                    due_sections,
                )
                raw_snapshot.update(update)
                snapshot = _public_topology_snapshot(raw_snapshot)
                self._latest_topology_snapshot = snapshot
                self._topology_sequence += 1

                refresh_completed_at = time.monotonic()
                for index in due_groups:
                    interval, _ = refresh_groups[index]
                    next_refresh[index] = refresh_completed_at + interval

                delta = dict(snapshot)
                for section in delta_sections:
                    if section not in snapshot:
                        continue
                    value = snapshot[section]
                    if section in previous_sections and previous_sections[section] == value:
                        delta.pop(section, None)
                    else:
                        previous_sections[section] = value

                await self._broadcast_public({
                    "type": "topology_snapshot",
                    "sequence": self._topology_sequence,
                    "snapshot": delta,
                })
            except asyncio.CancelledError:
                raise
            except Exception as exc:
                await self._broadcast_public({
                    "type": "topology_snapshot_error",
                    "error": str(exc),
                })
                retry_at = time.monotonic() + 15.0

            next_due = retry_at if retry_at is not None else min(next_refresh)
            remaining = max(0.0, next_due - time.monotonic())
            try:
                await asyncio.wait_for(self._stop_event.wait(), timeout=remaining)
            except asyncio.TimeoutError:
                pass

    @staticmethod
    def _public_message(message: dict[str, Any]) -> Optional[dict[str, Any]]:
        """Return the topology-safe subset of a SysView relay message."""
        def _channel(entry: Any) -> Optional[dict[str, Any]]:
            if not isinstance(entry, dict):
                return None
            payload = entry.get("payload")
            if not isinstance(payload, dict):
                return None
            allowed = {
                "peerId", "state", "tx", "channelId", "channelNo", "lastDstId",
                "lastSrcId", "siteId", "p25RfssId", "sysId", "vControl",
                "dmrTSCCEnable", "dmrCC", "p25CtrlEnable", "p25CC",
                "nxdnCtrlEnable", "nxdnCC",
            }
            return {
                "peerId": entry.get("peerId"),
                "uniqueId": entry.get("uniqueId"),
                "lastSeen": entry.get("lastSeen"),
                "payload": {key: payload[key] for key in allowed if key in payload},
            }

        message_type = str(message.get("type") or "")
        if message_type == "system_watch_state":
            return {
                "type": "topology_state",
                "state": str(message.get("state") or "unknown"),
            }
        if message_type == "net_event":
            payload = message.get("payload")
            if isinstance(payload, dict) and payload.get("type") in {"call_start", "call_end"}:
                allowed = {
                    "type", "peerId", "srcId", "dstId", "streamId", "mode",
                    "slot", "channelNo", "group", "duration", "reason",
                }
                return {
                    "type": "net_event",
                    "source": "sysview",
                    "generatedAt": message.get("generatedAt", time.time()),
                    "payload": {key: payload[key] for key in allowed if key in payload},
                }
        if message_type in {"system_watch_peer_tiles", "system_watch_snapshot"}:
            channels = [
                channel for channel in (_channel(entry) for entry in message.get("tiles", []))
                if channel is not None
            ]
            return {
                "type": "topology_channels",
                "peerId": message.get("peerId"),
                "replaceAll": message_type == "system_watch_snapshot",
                "channels": channels,
                "generatedAt": message.get("generatedAt", time.time()),
            }
        return None

    def snapshot_message(self) -> dict[str, Any]:
        tiles = sorted(
            self._latest_tiles.values(),
            key=lambda item: (
                int(item.get("peerId") or 0),
                int(item.get("uniqueId") or 0),
                str(item.get("tileKey") or ""),
            ),
        )
        return {
            "type": "system_watch_snapshot",
            "source": "sysview",
            "url": self.url,
            "count": len(tiles),
            "tiles": tiles,
            "generatedAt": time.time(),
        }

    def topology_snapshot_message(self) -> dict[str, Any]:
        """Return the public, sanitized channel snapshot used by topology clients."""
        message = self._public_message(self.snapshot_message())
        return message if message is not None else {
            "type": "topology_channels",
            "replaceAll": True,
            "channels": [],
        }

    def topology_data_snapshot(self) -> Optional[dict[str, Any]]:
        """Return the latest shared FNE snapshot after collection completes."""
        if self._latest_topology_snapshot is None:
            return None
        return dict(self._latest_topology_snapshot)

    def _replace_peer_tiles(self, peer_id: int, payload: dict[str, Any], last_seen: float) -> dict[str, Any]:
        new_tiles = _normalize_peer_tiles(peer_id, payload, last_seen)
        old_keys = self._peer_tile_keys.get(peer_id, set())

        for tile_key in old_keys:
            self._latest_tiles.pop(tile_key, None)

        new_keys: set[str] = set()
        for tile in new_tiles:
            tile_key = str(tile.get("tileKey") or "")
            if not tile_key:
                continue
            self._latest_tiles[tile_key] = tile
            new_keys.add(tile_key)

        self._peer_tile_keys[peer_id] = new_keys
        return {
            "type": "system_watch_peer_tiles",
            "peerId": peer_id,
            "removedKeys": sorted(old_keys - new_keys),
            "tiles": new_tiles,
            "lastSeen": last_seen,
        }

    async def _flush_public_channels(self) -> None:
        """Send the newest per-peer channel states as one bounded-rate batch."""
        await asyncio.sleep(0.1)
        async with self._lock:
            updates = list(self._public_channel_updates.values())
            self._public_channel_updates.clear()
            clients = list(self._public_clients)
            self._public_flush_task = None

        if not updates or not clients:
            return

        payload = json.dumps(
            {"type": "topology_channel_batch", "updates": updates},
            separators=(",", ":"),
            default=str,
        )
        stale: list[WebSocket] = []
        for client in clients:
            try:
                await client.send_text(payload)
            except Exception:
                stale.append(client)

        if stale:
            async with self._lock:
                for client in stale:
                    self._public_clients.discard(client)

    async def _queue_public_channel_update(self, message: dict[str, Any]) -> None:
        """Retain only the newest public channel update for each peer."""
        peer_id = int(message.get("peerId") or 0)
        if peer_id <= 0:
            return

        async with self._lock:
            self._public_channel_updates[peer_id] = message
            if self._public_flush_task is None or self._public_flush_task.done():
                self._public_flush_task = asyncio.create_task(self._flush_public_channels())

    async def _broadcast(self, message: dict[str, Any]) -> None:
        payload = json.dumps(message, separators=(",", ":"), default=str)
        async with self._lock:
            clients = list(self._clients)
            public_clients = list(self._public_clients)

        stale: list[WebSocket] = []
        for client in clients:
            try:
                await client.send_text(payload)
            except Exception:
                stale.append(client)

        if stale:
            async with self._lock:
                for client in stale:
                    self._clients.discard(client)

        public_message = self._public_message(message)
        if public_message is None:
            return
        if public_message.get("type") == "topology_channels" and not public_message.get("replaceAll"):
            await self._queue_public_channel_update(public_message)
            return
        public_payload = json.dumps(public_message, separators=(",", ":"), default=str)
        stale_public: list[WebSocket] = []
        for client in public_clients:
            try:
                await client.send_text(public_payload)
            except Exception:
                stale_public.append(client)
        if stale_public:
            async with self._lock:
                for client in stale_public:
                    self._public_clients.discard(client)

    async def _run(self) -> None:
        backoff = 1.0
        while not self._stop_event.is_set():
            url = self.url
            if not url:
                return

            try:
                await self._broadcast({
                    "type": "system_watch_state",
                    "state": "connecting",
                    "url": url,
                })

                async with websockets.connect(url, ping_interval=20, ping_timeout=20, close_timeout=5) as ws:
                    backoff = 1.0
                    await self._broadcast({
                        "type": "system_watch_state",
                        "state": "connected",
                        "url": url,
                    })

                    async for raw_message in ws:
                        if self._stop_event.is_set():
                            break

                        if isinstance(raw_message, bytes):
                            raw_message = raw_message.decode("utf-8", errors="ignore")

                        try:
                            message = json.loads(raw_message)
                        except Exception:
                            continue

                        if not isinstance(message, dict):
                            continue

                        message_type = str(message.get("type") or "")

                        if message_type == "peer_status":
                            peer_id = int(message.get("peerId") or 0)
                            payload = message.get("payload")
                            if not isinstance(payload, dict):
                                payload = {}

                            last_seen = time.time()
                            normalized = self._replace_peer_tiles(peer_id, payload, last_seen)
                            await self._broadcast(normalized)
                        else:
                            await self._broadcast(message)

            except asyncio.CancelledError:
                raise
            except Exception as exc:
                if self._stop_event.is_set():
                    break
                await self._broadcast({
                    "type": "system_watch_state",
                    "state": "disconnected",
                    "url": url,
                    "error": str(exc),
                })
                try:
                    await asyncio.wait_for(self._stop_event.wait(), timeout=backoff)
                except asyncio.TimeoutError:
                    backoff = min(backoff * 2.0, 15.0)

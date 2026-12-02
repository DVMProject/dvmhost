#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
#/*
#* Digital Voice Modem - FNE CLI/Web UI Management Platform
#* GPLv2 Open Source. Use is subject to license terms.
#* DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
#*
#*  Copyright (C) 2026 DVMProject Authors
#*
#*/
"""
DVM FNE CLI/Web UI Management Platform - SSE Streaming Routes
"""

import asyncio
import json
import sqlite3
import glob
import time
from collections import deque
from pathlib import Path
from typing import Any, AsyncIterator, Iterable, List, Mapping, Optional

import aiofiles
from fastapi import APIRouter, Request
from starlette.responses import StreamingResponse

from dvmfnemgmt.core.config import ConsoleConfig
from dvmfnemgmt.operations.call_records import CallRecordManager, load_call_record_names
from dvmfnemgmt.web.federation import FederationManager

router = APIRouter()
public_router = APIRouter()
_TOPOLOGY_HISTORY_WINDOW_MS = 2 * 60 * 60 * 1000
_TOPOLOGY_HISTORY_LIMIT = 5000
_TOPOLOGY_HISTORY_CACHE_SEC = 30


async def _collect_topology_snapshot(
    cfg: ConsoleConfig,
    sections: Optional[Iterable[str]] = None,
) -> dict:
    """Collect the read-only FNE data used by the topology display."""
    from dvmfnemgmt.core.api_client import DVMAPIClient

    client = DVMAPIClient(
        host=cfg.api_host,
        port=cfg.system_port,
        password=cfg.system_acl,
    )
    commands = {
        "status": "status",
        "version": "version",
        "peers": "fne-peerlist",
        "talkgroups": "fne-tgidlist",
        "stats": "fne-stats",
        "spanningTree": "fne-spanning-tree",
        "affiliations": "fne-affs",
        "grants": "fne-grants",
    }

    selected = list(commands) if sections is None else [
        section for section in sections if section in commands
    ]

    def _collect_commands() -> List[dict]:
        results = []
        for section in selected:
            try:
                result = client.call(commands[section])
                results.append(
                    result if isinstance(result, dict) else {"success": False}
                )
            except Exception as exc:
                results.append({"success": False, "error": str(exc)})
        return results

    # DVMAPIClient serializes authentication and requests per FNE endpoint.
    # Queue the complete collection as one worker job rather than occupying one
    # thread-pool worker per command while they wait on the endpoint lock.
    results = await asyncio.to_thread(_collect_commands)
    snapshot = dict(zip(selected, results))
    snapshot["fetchedAt"] = int(time.time() * 1000)
    snapshot["online"] = any(
        payload.get("success", True)
        for payload in results
        if isinstance(payload, dict)
    )
    return snapshot


def _public_topology_snapshot(snapshot: dict) -> dict:
    """Remove private endpoint and configuration data from a topology snapshot."""
    def _tree_node(node: Any) -> dict:
        if not isinstance(node, dict):
            return {}
        return {
            "id": node.get("id"),
            "masterId": node.get("masterId"),
            "identity": node.get("identity"),
            "children": [_tree_node(child) for child in node.get("children", []) if isinstance(child, dict)],
        }

    peer_fields = {"peerId", "parentPeerId", "connected", "pingsReceived"}
    stat_fields = {
        "peerId", "masterId", "lastPing", "pingsReceived", "missedMetadataUpdates",
        "isConsole", "isSysView", "isNeighbor", "isReplica",
    }
    grant_fields = {
        "peerId", "srcId", "dstId", "tgid", "src", "dst", "streamId",
        "slot", "channelNo", "mode", "group",
    }

    peers = []
    for peer in snapshot.get("peers", {}).get("peers", []):
        if not isinstance(peer, dict):
            continue
        public_peer = {key: peer[key] for key in peer_fields if key in peer}
        voice_channels = peer.get("voiceChannels")
        if isinstance(voice_channels, list):
            public_peer["voiceChannels"] = [
                channel_id for channel_id in voice_channels
                if isinstance(channel_id, int) and channel_id > 0
            ]
        config = peer.get("config")
        if isinstance(config, dict):
            public_peer["config"] = {
                key: config[key]
                for key in (
                    "identity", "software", "conventionalPeer", "externalPeer",
                    "consolePeer", "sysView", "dmrTSCCEnable", "dmrCC",
                    "p25CtrlEnable", "p25CC", "nxdnCtrlEnable", "nxdnCC",
                )
                if key in config
            }
        peers.append(public_peer)

    stats = [
        {key: item[key] for key in stat_fields if key in item}
        for item in snapshot.get("stats", {}).get("peerStats", [])
        if isinstance(item, dict)
    ]
    affiliations = []
    affiliation_count = 0
    source_peers = {}
    for item in snapshot.get("affiliations", {}).get("affiliations", []):
        if not isinstance(item, dict):
            continue
        peer_affiliations = item.get("affiliations", [])
        if not isinstance(peer_affiliations, list):
            peer_affiliations = []
        tgids = sorted({
            int(affiliation.get("dstId"))
            for affiliation in peer_affiliations
            if isinstance(affiliation, dict) and affiliation.get("dstId") is not None
        })
        affiliation_count += len(peer_affiliations)
        for affiliation in peer_affiliations:
            if isinstance(affiliation, dict) and affiliation.get("srcId") is not None:
                source_peers[int(affiliation["srcId"])] = item.get("peerId")
        affiliations.append({"peerId": item.get("peerId"), "tgids": tgids})

    grants = []
    for item in snapshot.get("grants", {}).get("grants", []):
        if not isinstance(item, dict):
            continue
        public_grant = {key: item[key] for key in grant_fields if key in item}
        try:
            source_id = int(item.get("srcId"))
        except (TypeError, ValueError):
            source_id = None
        try:
            source_peer = int(item.get("peerId") or item.get("ssrc") or 0)
        except (TypeError, ValueError):
            source_peer = 0
        if source_peer <= 0:
            source_peer = source_peers.get(source_id)
        if source_peer is not None:
            public_grant["peerId"] = source_peer
        grants.append(public_grant)

    talkgroups = []
    for item in snapshot.get("talkgroups", {}).get("tgs", []):
        if not isinstance(item, dict):
            continue
        source = item.get("source") if isinstance(item.get("source"), dict) else {}
        config = item.get("config") if isinstance(item.get("config"), dict) else {}
        try:
            tgid = int(source.get("tgid"))
            slot = int(source.get("slot", 0))
        except (TypeError, ValueError):
            continue
        rule = {
            "tgid": tgid,
            "slot": slot,
            "active": bool(config.get("active", True)),
            "affiliated": bool(config.get("affiliated", False)),
        }
        for key in ("inclusion", "exclusion", "always"):
            values = config.get(key, [])
            rule[key] = [value for value in values if isinstance(value, int) and value > 0] if isinstance(values, list) else []
        talkgroups.append(rule)

    status = snapshot.get("status", {})
    version = snapshot.get("version", {})
    tree = snapshot.get("spanningTree", {}).get("masterTree", [])
    summary_stats = snapshot.get("stats", {})
    return {
        "online": bool(snapshot.get("online")),
        "fetchedAt": snapshot.get("fetchedAt"),
        "status": {
            key: status[key]
            for key in ("peerId", "identity")
            if isinstance(status, dict) and key in status
        },
        "version": {
            key: version[key]
            for key in ("version", "appVersion")
            if isinstance(version, dict) and key in version
        },
        "peers": {"peers": peers},
        "stats": {
            "peerStats": stats,
            **{
                key: summary_stats[key]
                for key in (
                    "totalCallsProcessed", "totalCallCollisions",
                    "ridTotalEntries", "tgTotalEntries",
                )
                if isinstance(summary_stats, dict) and isinstance(summary_stats.get(key), int)
            },
        },
        "spanningTree": {"masterTree": [_tree_node(node) for node in tree if isinstance(node, dict)]},
        "grants": {
            "grants": grants,
            "available": isinstance(snapshot.get("grants"), dict)
            and isinstance(snapshot["grants"].get("grants"), list)
            and snapshot["grants"].get("success", True) is not False,
        },
        "talkgroups": talkgroups,
        "affiliations": {"affiliations": affiliations},
        "sourcePeers": [
            {"srcId": src_id, "peerId": peer_id}
            for src_id, peer_id in sorted(source_peers.items())
        ],
        "affiliationCount": affiliation_count,
    }




def _encode_sse(message: Mapping[str, Any]) -> str:
    """Encode a single SSE message from a mapping payload."""
    lines = []

    event = message.get("event")
    if event:
        lines.append(f"event: {event}")

    event_id = message.get("id")
    if event_id is not None:
        lines.append(f"id: {event_id}")

    retry = message.get("retry")
    if retry is not None:
        lines.append(f"retry: {retry}")

    data = message.get("data", "")
    for line in str(data).splitlines() or [""]:
        lines.append(f"data: {line}")

    return "\n".join(lines) + "\n\n"


def _event_source_response(generator: AsyncIterator[Mapping[str, Any]]) -> StreamingResponse:
    """Return a standard SSE streaming response without external dependencies."""

    async def _stream() -> AsyncIterator[str]:
        async for message in generator:
            yield _encode_sse(message)

    return StreamingResponse(
        _stream(),
        media_type="text/event-stream",
        headers={
            "Cache-Control": "no-cache",
            "Connection": "keep-alive",
            "X-Accel-Buffering": "no",
        },
    )


def _cfg(request: Request) -> ConsoleConfig:
    return request.app.state.config


def _fed(request: Request) -> FederationManager:
    return request.app.state.federation


def _selected_target(request: Request):
    return _fed(request).selected_target_from_request(request)


def _proxied_request_path(request: Request) -> str:
    path = request.url.path
    root_path = str(request.scope.get("root_path") or request.app.root_path or "")
    if not root_path or root_path == "/":
        return path
    if path == root_path:
        return "/"
    if path.startswith(root_path + "/"):
        return path[len(root_path):]
    return path


def _proxy_headers(upstream_headers) -> dict:
    copied = {}
    allowed = {
        "content-type",
        "cache-control",
        "connection",
        "x-accel-buffering",
    }
    for key, value in upstream_headers.items():
        if key.lower() in allowed:
            copied[key] = value
    return copied


async def _proxy_if_remote_stream(request: Request):
    target = _selected_target(request)
    if target.is_local:
        return None

    fed = _fed(request)
    body = await request.body()
    query = dict(request.query_params.multi_items())
    accept = request.headers.get("accept", "*/*")
    content_type = request.headers.get("content-type", "")

    upstream = await asyncio.to_thread(
        fed.proxy_request,
        target,
        request.method,
        _proxied_request_path(request),
        query,
        body,
        content_type,
        accept,
        True,
    )

    def _iter_stream():
        try:
            for chunk in upstream.iter_content(chunk_size=1024):
                if chunk:
                    yield chunk
        finally:
            upstream.close()

    return StreamingResponse(
        _iter_stream(),
        status_code=upstream.status_code,
        headers=_proxy_headers(upstream.headers),
        media_type=upstream.headers.get("content-type", "text/event-stream"),
    )


def _resolve_log_source(cfg: ConsoleConfig, log_type: str) -> tuple[Path, str]:
    normalized = log_type.replace("-", "_")

    if normalized != "system":
        raise ValueError(f"Unknown log type: {log_type}")
    return Path(cfg.log_file), normalized


def _line_matches_prefix(line: str, mode: str, cfg: ConsoleConfig) -> bool:
    if mode == "system":
        return cfg.log_prefix_system in line
    return mode == "system" and cfg.log_prefix_system in line


def _tail_filtered_lines(path: Path, limit: int, matches, max_bytes: int = 4 * 1024 * 1024) -> list[str]:
    if limit <= 0:
        return []
    if not path.exists():
        return []

    kept: deque[str] = deque(maxlen=limit)
    chunk_size = 64 * 1024

    with path.open("rb") as fh:
        fh.seek(0, 2)
        pos = fh.tell()
        buffer = b""
        bytes_read = 0

        while pos > 0 and bytes_read < max_bytes:
            read_size = chunk_size if pos >= chunk_size else pos
            pos -= read_size
            fh.seek(pos)
            chunk = fh.read(read_size)
            bytes_read += read_size
            buffer = chunk + buffer

            if b"\n" not in buffer and pos > 0:
                continue

            parts = buffer.split(b"\n")
            buffer = parts[0]

            for raw in reversed(parts[1:]):
                line = raw.decode("utf-8", errors="ignore").rstrip("\r")
                if not line:
                    continue
                if not matches(line):
                    continue
                kept.appendleft(line)
                if len(kept) >= limit:
                    return list(kept)

    return list(kept)


@router.get("/logs/{log_type}")
async def stream_logs(request: Request, log_type: str):
    """SSE endpoint that streams a live log tail."""
    proxied = await _proxy_if_remote_stream(request)
    if proxied is not None:
        return proxied

    cfg = _cfg(request)

    try:
        log_path, mode = _resolve_log_source(cfg, log_type)
    except (ValueError, FileNotFoundError, PermissionError) as exc:
        async def _error():
            yield {"data": f"ERROR: {exc}"}
        return _event_source_response(_error())

    async def event_generator():
        # Send the last 100 lines as the initial batch
        if log_path.exists():
            try:
                initial = await asyncio.to_thread(
                    _tail_filtered_lines,
                    log_path,
                    100,
                    lambda line: _line_matches_prefix(line, mode, cfg),
                )
                for line in initial:
                    yield {"data": line}
            except Exception:
                pass

        # Tail the file
        if not log_path.exists():
            yield {"data": f"Log file not found: {log_path}"}
            return

        async with aiofiles.open(log_path, "r") as f:
            # Seek to end
            await f.seek(0, 2)
            last_heartbeat = time.monotonic()

            while True:
                if await request.is_disconnected():
                    break

                line = await f.readline()
                if line:
                    clean = line.rstrip()
                    if _line_matches_prefix(clean, mode, cfg):
                        yield {"data": clean}
                    last_heartbeat = time.monotonic()
                else:
                    # Heartbeat prevents intermediate proxies/clients from appearing hung.
                    if time.monotonic() - last_heartbeat > 10:
                        yield {"event": "heartbeat", "data": "ping"}
                        last_heartbeat = time.monotonic()
                    await asyncio.sleep(0.5)

    return _event_source_response(event_generator())


@router.get("/status")
async def stream_status(request: Request):
    """SSE endpoint that pushes status updates every 15 seconds."""
    proxied = await _proxy_if_remote_stream(request)
    if proxied is not None:
        return proxied

    import socket
    import json
    from dvmfnemgmt.core.process_manager import ProcessManager
    from dvmfnemgmt.core.api_client import DVMAPIClient

    cfg = _cfg(request)
    templates = request.app.state.templates

    async def event_generator():
        proc_mgr = ProcessManager()
        api_client = DVMAPIClient(
            host=cfg.api_host, port=cfg.system_port,
            password=cfg.system_acl,
        )

        while True:
            if await request.is_disconnected():
                break

            try:
                services = await asyncio.to_thread(proc_mgr.get_all_services)
                stats_raw = await asyncio.to_thread(api_client.get_stats)
                stats = stats_raw if stats_raw.get("success", True) else {}

                try:
                    span_raw = await asyncio.to_thread(api_client.call, "fne-spanning-tree")
                    spanning_tree = (
                        span_raw.get("masterTree", [])
                        if span_raw.get("success", True)
                        else []
                    )
                except Exception:
                    spanning_tree = []

                html = templates.get_template("fragments/status.html").render({
                    "services": services,
                    "stats": stats,
                    "spanning_tree": spanning_tree,
                    "system_watch_enabled": cfg.system_watch_enabled,
                    "request": request,
                })
                yield {"data": html}

            except Exception as exc:
                yield {"data": f"<p class='text-red-400'>Error: {exc}</p>"}

            await asyncio.sleep(15)

    return _event_source_response(event_generator())


@router.get("/affiliations")
async def stream_affiliations(request: Request):
    """SSE endpoint that pushes affiliation updates every 30 seconds."""
    cfg = _cfg(request)
    templates = request.app.state.templates

    # Resolve the same optional system ACL names used by CLI and web call records.
    rid_names, tg_names = await asyncio.to_thread(load_call_record_names, cfg)
    rid_names = {str(rid): name for rid, name in rid_names.items()}
    tg_names = {str(tgid): name for tgid, name in tg_names.items()}

    async def event_generator():
        from dvmfnemgmt.core.api_client import DVMAPIClient
        api_client = DVMAPIClient(
            host=cfg.api_host, port=cfg.system_port,
            password=cfg.system_acl,
        )

        while True:
            if await request.is_disconnected():
                break

            try:
                result = await asyncio.to_thread(api_client.call, "fne-affs")
                affiliations = (
                    result.get("affiliations", [])
                    if result.get("success", True)
                    else []
                )
                html = templates.get_template("fragments/affiliations.html").render({
                    "affiliations": affiliations,
                    "rid_names": rid_names,
                    "tg_names": tg_names,
                    "request": request,
                })
                yield {"data": html}
            except Exception as exc:
                yield {"data": f"<p class='text-red-400'>Error: {exc}</p>"}

            await asyncio.sleep(30)

    return _event_source_response(event_generator())


@public_router.get("/topology")
async def stream_topology(request: Request):
    """Stream cached FNE topology snapshots as a WebSocket fallback."""
    relay = getattr(request.app.state, "system_watch", None)

    async def event_generator():
        previous_sections: dict[str, Any] = {}
        previous_fetched_at: Optional[int] = None
        delta_sections = (
            "peers",
            "spanningTree",
            "talkgroups",
            "affiliations",
            "sourcePeers",
            "channels",
        )

        while True:
            if await request.is_disconnected():
                break

            snapshot = relay.topology_data_snapshot() if relay is not None else None
            if snapshot is None:
                await asyncio.sleep(0.25)
                continue
            fetched_at = snapshot.get("fetchedAt")
            if fetched_at == previous_fetched_at:
                await asyncio.sleep(0.25)
                continue
            previous_fetched_at = fetched_at
            if relay is not None:
                snapshot["channels"] = relay.topology_snapshot_message().get("channels", [])

            # Send large, slow-changing sections only when their content changes.
            # The browser merges omitted sections with its preceding snapshot.
            for section in delta_sections:
                if section not in snapshot:
                    continue
                value = snapshot[section]
                if section in previous_sections and previous_sections[section] == value:
                    snapshot.pop(section)
                else:
                    previous_sections[section] = value

            yield {"data": json.dumps(snapshot, separators=(",", ":"))}
            await asyncio.sleep(5)

    return _event_source_response(event_generator())


@public_router.get("/topology/history")
async def topology_history(request: Request):
    """Return a small, read-only completed-call seed for topology analytics."""
    cfg = _cfg(request)
    now_ms = int(time.time() * 1000)
    since_ms = now_ms - _TOPOLOGY_HISTORY_WINDOW_MS
    cache = request.app.state.topology_history_cache
    database = str(cfg.metrics_db_file) if cfg.metrics_db_file else None
    async with request.app.state.topology_history_lock:
        cache_age = time.monotonic() - float(cache["loadedAt"])
        if cache["database"] != database or not cache["loadedAt"] or cache_age >= _TOPOLOGY_HISTORY_CACHE_SEC:
            manager = CallRecordManager(metrics_db_file=str(cfg.metrics_db_file) if cfg.metrics_db_file else None)
            try:
                calls = await asyncio.to_thread(
                    manager.query_recent_calls, since_ms, _TOPOLOGY_HISTORY_LIMIT, 200
                )
            except (FileNotFoundError, OSError, sqlite3.Error, ValueError):
                calls = []
            cache["database"] = database
            cache["calls"] = calls
            cache["loadedAt"] = time.monotonic()
        else:
            calls = cache["calls"]
    return {
        "generatedAt": now_ms,
        "since": since_ms,
        "calls": [
            {
                "startedAt": int(call.start_time.timestamp() * 1000),
                "endedAt": int(call.end_time.timestamp() * 1000),
                "durationMs": call.duration_ms,
                "mode": call.mode,
                "srcId": call.source_id,
                "dstId": call.dest_id,
                "peerId": call.peer_id,
                "forwardedPeerIds": list(call.forwarded_peer_ids),
                "streamId": call.stream_id,
                "slot": call.slot,
            }
            for call in calls
        ],
    }


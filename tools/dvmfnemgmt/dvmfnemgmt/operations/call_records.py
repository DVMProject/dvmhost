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
"""
Call record querying operations.
Reads completed calls from the system FNE SQLite metrics database.
"""

import csv
import yaml
import sqlite3
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple
from datetime import datetime
from dataclasses import dataclass

from dvmfnemgmt.core.config import ConsoleConfig
from dvmfnemgmt.operations.radio_ids import RadioIDManager


@dataclass
class CompletedCall:
    """Represents one completed call stored in the FNE metrics database."""

    start_time: datetime
    end_time: datetime
    duration_ms: int
    mode: str
    source_id: int
    dest_id: int
    peer_id: int
    stream_id: int
    slot: Optional[int] = None
    forwarded_peer_ids: Tuple[int, ...] = ()


class CallRecordManager:
    """Query completed calls from the configured FNE metrics database."""

    def __init__(self, metrics_db_file: Optional[str] = None):
        """Use an existing FNE SQLite database; never create a database."""
        self.metrics_db_file = Path(metrics_db_file) if metrics_db_file else None

    def _require_database(self) -> Path:
        """Return the configured database or explain why records are unavailable."""
        if self.metrics_db_file is None:
            raise ValueError("Call records are not configured. Set METRICS_DB_FILE in console.conf.")
        if not self.metrics_db_file.is_file():
            raise FileNotFoundError(f"Metrics database not found: {self.metrics_db_file}")
        return self.metrics_db_file

    @staticmethod
    def _unsigned_stream_id(stream_id: int) -> int:
        """Normalize legacy signed SQLite stream IDs to their uint32 value."""
        return int(stream_id) & 0xFFFFFFFF

    @staticmethod
    def _query_forwarded_peer_ids(
        connection: sqlite3.Connection, call_event_ids: List[int]
    ) -> Dict[int, Tuple[int, ...]]:
        """Return forwarded peers for call rows, tolerating interim databases."""
        if not call_event_ids:
            return {}
        table_rows = connection.execute(
            "SELECT name FROM sqlite_master WHERE type = 'table' "
            "AND name IN ('call_event_forwarded', 'call_event_receiver')"
        ).fetchall()
        table_names = {row[0] for row in table_rows}
        if "call_event_forwarded" in table_names:
            table_name = "call_event_forwarded"
        elif "call_event_receiver" in table_names:
            table_name = "call_event_receiver"
        else:
            return {}

        grouped: Dict[int, List[int]] = {}
        for offset in range(0, len(call_event_ids), 900):
            chunk = call_event_ids[offset:offset + 900]
            placeholders = ",".join("?" for _ in chunk)
            rows = connection.execute(
                f"SELECT call_event_id, peer_id FROM {table_name} "
                f"WHERE call_event_id IN ({placeholders}) "
                "ORDER BY call_event_id, peer_id",
                chunk,
            ).fetchall()
            for call_event_id, forwarded_peer_id in rows:
                grouped.setdefault(call_event_id, []).append(forwarded_peer_id)
        return {
            call_event_id: tuple(peer_ids)
            for call_event_id, peer_ids in grouped.items()
        }

    def query_completed_calls(
        self,
        tgid: Optional[int] = None,
        peer_id: Optional[int] = None,
        mode: Optional[str] = None,
        start_time: Optional[datetime] = None,
        end_time: Optional[datetime] = None,
        page: int = 1,
        page_size: int = 50,
    ) -> Tuple[List[CompletedCall], int]:
        """Return a filtered page of completed calls and the total match count."""
        self._require_database()
        if page < 1:
            raise ValueError("Page must be at least 1")
        if page_size < 1 or page_size > 100:
            raise ValueError("Page size must be between 1 and 100")

        if start_time is not None and end_time is not None and (start_time.tzinfo is None) != (end_time.tzinfo is None):
            raise ValueError("Use the same timezone format for both times")
        if start_time is not None and end_time is not None and start_time > end_time:
            raise ValueError("Start time must not be after end time")
        if mode and mode not in {"Analog", "DMR", "NXDN", "P25", "P25 Phase 2"}:
            raise ValueError("Unsupported call mode")

        conditions = []
        parameters = []
        indexed_values = (("dst_id", tgid), ("peer_id", peer_id))
        for column, value in indexed_values:
            if value is not None:
                if value < 0:
                    raise ValueError("Call filter IDs must not be negative")
                conditions.append(f"{column} = ?")
                parameters.append(value)
        if mode:
            conditions.append("mode = ?")
            parameters.append(mode)
        if start_time is not None:
            conditions.append("ts_ns >= ?")
            parameters.append(int(start_time.timestamp() * 1_000_000_000))
        if end_time is not None:
            conditions.append("ts_ns <= ?")
            parameters.append(int(end_time.timestamp() * 1_000_000_000))

        where_clause = f" WHERE {' AND '.join(conditions)}" if conditions else ""
        uri = self.metrics_db_file.resolve().as_uri() + "?mode=ro"
        with sqlite3.connect(uri, uri=True, timeout=2.0) as connection:
            total = connection.execute(
                f"SELECT COUNT(*) FROM call_event{where_clause}", parameters
            ).fetchone()[0]
            rows = connection.execute(
                "SELECT id, ts_ns, peer_id, mode, stream_id, src_id, dst_id, "
                f"duration_ms, slot FROM call_event{where_clause} "
                "ORDER BY ts_ns DESC LIMIT ? OFFSET ?",
                [*parameters, page_size, (page - 1) * page_size],
            ).fetchall()
            forwarded_peer_ids = self._query_forwarded_peer_ids(
                connection, [row[0] for row in rows]
            )

        calls = []
        for (
            call_event_id,
            ts_ns,
            peer,
            call_mode,
            stream,
            source,
            dest,
            duration_ms,
            slot,
        ) in rows:
            end = datetime.fromtimestamp(ts_ns / 1_000_000_000)
            start = datetime.fromtimestamp((ts_ns - duration_ms * 1_000_000) / 1_000_000_000)
            calls.append(CompletedCall(
                start_time=start,
                end_time=end,
                duration_ms=duration_ms,
                mode=call_mode,
                source_id=source,
                dest_id=dest,
                peer_id=peer,
                stream_id=self._unsigned_stream_id(stream),
                slot=slot,
                forwarded_peer_ids=forwarded_peer_ids.get(call_event_id, ()),
            ))
        return calls, total

    def query_recent_calls(
        self,
        since_ms: int,
        limit: int = 5000,
        deadline_ms: int = 200,
    ) -> List[CompletedCall]:
        """Return a bounded recent-call seed for real-time displays.

        This deliberately avoids a count query and pagination offset. The
        ``idx_call_event_time`` index serves the lower time bound and reverse
        ordering, while the progress handler prevents an unhealthy database
        from delaying the caller indefinitely.
        """
        self._require_database()
        if since_ms < 0:
            raise ValueError("History start must not be negative")
        if limit < 1 or limit > 5000:
            raise ValueError("History limit must be between 1 and 5000")
        if deadline_ms < 25 or deadline_ms > 1000:
            raise ValueError("History deadline must be between 25 and 1000 milliseconds")

        deadline = time.monotonic() + deadline_ms / 1000
        uri = self.metrics_db_file.resolve().as_uri() + "?mode=ro"
        with sqlite3.connect(uri, uri=True, timeout=0.1) as connection:
            connection.execute("PRAGMA query_only = ON")
            connection.execute("PRAGMA busy_timeout = 100")
            connection.set_progress_handler(lambda: int(time.monotonic() >= deadline), 1000)
            rows = connection.execute(
                "SELECT id, ts_ns, peer_id, mode, stream_id, src_id, dst_id, "
                "duration_ms, slot FROM call_event WHERE ts_ns >= ? "
                "ORDER BY ts_ns DESC LIMIT ?",
                (since_ms * 1_000_000, limit),
            ).fetchall()
            forwarded_peer_ids = self._query_forwarded_peer_ids(
                connection, [row[0] for row in rows]
            )

        calls = []
        for (
            call_event_id,
            ts_ns,
            peer,
            call_mode,
            stream,
            source,
            dest,
            duration_ms,
            slot,
        ) in reversed(rows):
            end_ms = ts_ns // 1_000_000
            calls.append(CompletedCall(
                start_time=datetime.fromtimestamp((end_ms - duration_ms) / 1000),
                end_time=datetime.fromtimestamp(end_ms / 1000),
                duration_ms=duration_ms,
                mode=call_mode,
                source_id=source,
                dest_id=dest,
                peer_id=peer,
                stream_id=self._unsigned_stream_id(stream),
                slot=slot,
                forwarded_peer_ids=forwarded_peer_ids.get(call_event_id, ()),
            ))
        return calls


def load_call_record_names(config: ConsoleConfig) -> Tuple[Dict[int, str], Dict[int, str]]:
    """Load optional display names from the public system RID and talkgroup ACLs."""
    rid_names: Dict[int, str] = {}
    tg_names: Dict[int, str] = {}
    try:
        for entry in RadioIDManager(config).list_configured():
            try:
                rid = int(entry["rid"])
            except ValueError:
                continue
            if entry["alias"]:
                rid_names[rid] = entry["alias"]
    except (OSError, csv.Error):
        pass
    try:
        path = config.system_tgid_acl_file
        if path and path.is_file():
            data = yaml.safe_load(path.read_text()) or {}
            entries = data.get("groupVoice", []) if isinstance(data, dict) else []
            for entry in entries if isinstance(entries, list) else []:
                if not isinstance(entry, dict) or not isinstance(entry.get("source"), dict):
                    continue
                try:
                    tgid = int(entry["source"].get("tgid"))
                except (ValueError, TypeError):
                    continue
                name = str(entry.get("name") or entry.get("alias") or "").strip()
                if name:
                    tg_names[tgid] = name
    except (OSError, yaml.YAMLError):
        pass
    return rid_names, tg_names

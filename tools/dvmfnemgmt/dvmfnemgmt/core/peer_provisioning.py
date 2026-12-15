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
"""Current per-peer provisioning files shared with the FNE."""

import io
import os
import re
import shutil
import tempfile
from datetime import datetime
from pathlib import Path

from ruamel.yaml import YAML

from dvmfnemgmt.core.config import ConsoleConfig, EditableConfigFile


class PeerProvisioningStore:
    """Resolve fixed peer assets and publish generated configurations with backups."""

    FILES = {"config": "config.yml", "iden": "iden_table.dat"}
    FILE_ID = re.compile(r"provisioned-([1-9][0-9]{0,8})-(config|iden)\Z")

    def __init__(self, config: ConsoleConfig):
        self.enabled = config.peer_provisioning_enabled
        self.root = config.peer_provisioning_path.resolve() if config.peer_provisioning_path else None

    def peer_path(self, peer_id: int, create: bool = False) -> Path:
        if not self.enabled or self.root is None:
            raise KeyError("Peer provisioning is disabled")
        if not 1 <= peer_id < 999999999:
            raise ValueError("Invalid provisioning peer ID")
        path = self.root / str(peer_id)
        if path.is_symlink() or path.resolve().parent != self.root:
            raise ValueError("Peer provisioning directory must remain inside the configured location")
        if create:
            self.root.mkdir(parents=True, exist_ok=True, mode=0o750)
            path.mkdir(exist_ok=True, mode=0o750)
        return path

    def resolve(self, file_id: str) -> EditableConfigFile:
        match = self.FILE_ID.fullmatch(file_id)
        if match is None:
            raise KeyError("Unknown provisioned configuration file")
        peer_id, kind = match.groups()
        path = self.peer_path(int(peer_id)) / self.FILES[kind]
        if path.is_symlink() or not path.is_file():
            raise KeyError("Provisioned configuration file is unavailable")
        return EditableConfigFile(id=file_id, name=f"Peer {peer_id}: {path.name}", path=path)

    def peer_files(self, peer_id: int):
        """Return only the existing fixed assets for one peer, without scanning storage."""
        if not self.enabled:
            return []
        self.peer_path(peer_id)
        result = []
        for kind in self.FILES:
            try:
                result.append(self.resolve(f"provisioned-{peer_id}-{kind}"))
            except KeyError:
                continue
        return result

    def files(self):
        if not self.enabled or self.root is None or not self.root.is_dir():
            return []
        result = []
        for directory in sorted(self.root.iterdir()):
            if not re.fullmatch(r"[1-9][0-9]{0,8}", directory.name) or directory.is_symlink() or not directory.is_dir():
                continue
            for kind in self.FILES:
                try:
                    result.append(self.resolve(f"provisioned-{directory.name}-{kind}"))
                except (KeyError, ValueError):
                    continue
        return result

    @staticmethod
    def _backup(path: Path):
        if path.is_symlink():
            raise ValueError("Provisioning files must not be symbolic links")
        if path.exists():
            stamp = datetime.now().strftime("%Y%m%dT%H%M%S%f")
            backup = path.with_name(f"{path.name}.backup.{stamp}")
            shutil.copy2(path, backup)
            os.utime(backup, None)

    @classmethod
    def _write(cls, path: Path, content: bytes):
        cls._backup(path)
        mode = path.stat().st_mode & 0o7777 if path.exists() else 0o640
        fd, name = tempfile.mkstemp(prefix=f".{path.name}.", dir=str(path.parent))
        try:
            with os.fdopen(fd, "wb") as handle:
                handle.write(content)
                handle.flush()
                os.fsync(handle.fileno())
            os.chmod(name, mode)
            os.replace(name, path)
        finally:
            if os.path.exists(name):
                os.unlink(name)

    def save(self, request, bundle):
        """Validate all destinations, then replace current assets without revision directories."""
        if not self.enabled or self.root is None:
            raise KeyError("Peer provisioning is disabled")
        is_host = request.configuration_type != "bridge"
        identifiers = next((item.content for item in bundle.files if item.filename == "iden_table.dat"), None)
        if is_host and not identifiers:
            raise ValueError("Host provisioning requires an identifier table")
        prepared = []
        peers = set()
        for item in bundle.files:
            if not item.filename.endswith((".yml", ".yaml")):
                continue
            yaml = YAML(typ="rt")
            yaml.preserve_quotes = True
            yaml.indent(mapping=4, sequence=4, offset=2)
            configuration = yaml.load(item.content.decode("utf-8"))
            network = configuration["network"]
            peer_id = int(network["id"])
            if peer_id in peers:
                raise ValueError("Generated configurations must have distinct peer IDs")
            peers.add(peer_id)
            peer_path = self.peer_path(peer_id)
            network["remoteProvision"] = True
            if is_host:
                network["enable"] = True
                network["updateLookups"] = True
            else:
                network.pop("updateLookups", None)
            output = io.StringIO()
            yaml.dump(configuration, output)
            content = output.getvalue().encode("utf-8")
            if len(content) + len(identifiers or b"") + 68 > 8 * 1024 * 1024:
                raise ValueError("Provisioning bundle exceeds the FNE 8 MiB limit")
            for filename in self.FILES.values():
                destination = peer_path / filename
                if destination.is_symlink() or (destination.exists() and not destination.is_file()):
                    raise ValueError("Provisioning destinations must be regular files")
            prepared.append((peer_id, content))
        if not prepared:
            raise ValueError("No generated peer configurations to provision")
        result = []
        for peer_id, content in prepared:
            peer_path = self.peer_path(peer_id, create=True)
            if is_host:
                self._write(peer_path / "iden_table.dat", identifiers)
            elif (peer_path / "iden_table.dat").exists():
                self._backup(peer_path / "iden_table.dat")
                (peer_path / "iden_table.dat").unlink()
            self._write(peer_path / "config.yml", content)
            result.append({"peerId": peer_id, "files": ["config.yml", "iden_table.dat"] if is_host else ["config.yml"]})
        return result

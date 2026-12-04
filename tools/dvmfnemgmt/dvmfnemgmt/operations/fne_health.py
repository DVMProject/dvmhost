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
"""Read-only FNE health collection shared by CLI and web interfaces."""

from typing import Any, Dict, List

from dvmfnemgmt.core.api_client import DVMAPIClient
from dvmfnemgmt.core.config import ConsoleConfig, FNEHealthTargetConfig


def collect_fne_health(target: FNEHealthTargetConfig, timeout: int) -> Dict[str, Any]:
    """Collect and normalize one FNE health response without exposing credentials."""
    client = DVMAPIClient(
        host=target.host,
        port=target.port,
        password=target.password,
        use_ssl=target.use_ssl,
        verify_ssl=target.verify_ssl,
        timeout=float(timeout),
        max_retries=0,
    )
    result = client.call("fne-health")
    health = result.get("health") if isinstance(result, dict) else None
    if isinstance(result, dict) and result.get("success", False) and isinstance(health, dict):
        normalized = dict(health)
        normalized["overall"] = str(normalized.get("overall") or "unknown").lower()
        normalized.setdefault("reasonCodes", [])
        normalized.setdefault("reasons", [])
    else:
        detail = "FNE health API did not return health data"
        if isinstance(result, dict):
            detail = str(result.get("error") or result.get("message") or detail)
        normalized = {
            "overall": "unreachable",
            "reasonCodes": ["REST_API_UNREACHABLE"],
            "reasons": [detail],
        }

    return {
        "id": target.id,
        "name": target.name,
        "endpoint": f"{'https' if target.use_ssl else 'http'}://{target.host}:{target.port}",
        "health": normalized,
    }


class FNEHealthManager:
    """Collect health state for every configured FNE endpoint."""

    def __init__(self, config: ConsoleConfig):
        self.config = config

    def collect(self, targets=None) -> List[Dict[str, Any]]:
        """Return normalized health for selected targets or all enabled FNEs."""
        return [
            collect_fne_health(target, self.config.fne_health_timeout_sec)
            for target in (self.config.enabled_fne_health_targets() if targets is None else targets)
        ]

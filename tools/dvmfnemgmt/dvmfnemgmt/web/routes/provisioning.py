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
"""Starter configuration validation, downloads, and optional peer storage."""

import asyncio
from urllib.parse import quote

from fastapi import APIRouter, HTTPException, Request
from fastapi.responses import JSONResponse, Response

from dvmfnemgmt.provisioning import ProvisioningRequest, generate_bundle, summarize_request
from dvmfnemgmt.core.peer_provisioning import PeerProvisioningStore
from .api import _proxy_if_remote

router = APIRouter()


@router.post("/validate")
async def validate_provisioning(payload: ProvisioningRequest, request: Request):
    proxied = await _proxy_if_remote(request)
    if proxied is not None:
        return proxied
    if request.app.state.config.peer_provisioning_enabled and payload.configuration_type != "bridge":
        payload.network_behavior.update_lookups = True
    bundle = await asyncio.to_thread(generate_bundle, payload)
    return JSONResponse({
        "valid": True, "configurationType": payload.configuration_type,
        "files": [item.filename for item in bundle.files], "warnings": bundle.warnings,
        "summary": summarize_request(payload, bundle),
        "storageEnabled": request.app.state.config.peer_provisioning_enabled,
    }, headers={"Cache-Control": "no-store"})


@router.post("/generate")
async def generate_provisioning(payload: ProvisioningRequest, request: Request):
    proxied = await _proxy_if_remote(request)
    if proxied is not None:
        return proxied
    if request.app.state.config.peer_provisioning_enabled and payload.configuration_type != "bridge":
        payload.network_behavior.update_lookups = True
    bundle = await asyncio.to_thread(generate_bundle, payload)
    store = PeerProvisioningStore(request.app.state.config)
    if store.enabled:
        try:
            peers = await asyncio.to_thread(store.save, payload, bundle)
        except (KeyError, ValueError) as exc:
            raise HTTPException(status_code=422, detail=str(exc)) from exc
        except OSError as exc:
            raise HTTPException(status_code=500, detail=f"Unable to write peer provisioning files: {exc.strerror}") from exc
        return JSONResponse({"saved": True, "peers": peers}, headers={"Cache-Control": "no-store"})
    filename, media_type, content = bundle.download()
    return Response(content=content, media_type=media_type, headers={
        "Cache-Control": "no-store",
        "Content-Disposition": f"attachment; filename*=UTF-8''{quote(filename)}",
        "X-Content-Type-Options": "nosniff",
    })

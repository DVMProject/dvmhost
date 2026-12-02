/* SPDX-License-Identifier: GPL-2.0-only */
/**
 * Digital Voice Modem - FNE CLI/Web UI Management Platform
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 DVMProject Authors
 *
 */
/**
 * @file topology-effects.js
 * @brief Bounded call history, route trails, sparklines, and topology alerts.
 */
"use strict";
(function () {
    const topology = window.SkynetTopology;
    if (!topology) return;

    const historyWindowMs = 2 * 60 * 60 * 1000;
    const sparkWindowMs = 10 * 60 * 1000;
    const sparkBuckets = 20;
    const historyLimit = 5000;
    const calls = [];
    const callKeys = new Set();
    const liveStarts = new Map();
    let historyGeneration = 0;
    let sparkRenderTimer = null;

    /** Return a stable completed-call identity. */
    function historyKey(call) {
        return `${call.streamId ?? ""}:${call.startedAt ?? ""}:${call.peerId ?? ""}:${call.dstId ?? ""}`;
    }

    /** Correlate the REST grant fallback with its richer SysView replacement. */
    function liveKey(call) {
        return `${Number(call.peerId) || 0}:${Number(call.dstId ?? call.tgid) || 0}`;
    }

    /** Trim old history without allowing an unbounded browser-side collection. */
    function trimHistory(now = Date.now()) {
        const cutoff = now - historyWindowMs;
        while (calls.length && (Number(calls[0].endedAt) < cutoff || calls.length > historyLimit)) {
            callKeys.delete(historyKey(calls.shift()));
        }
    }

    /** Merge completed calls in chronological order and invalidate derived charts. */
    function addHistory(entries) {
        let changed = false;

        // normalize timestamps and IDs, then skip invalid or duplicate completed calls
        for (const entry of entries || []) {
            if (!entry || !Number.isFinite(Number(entry.startedAt)) || !Number.isFinite(Number(entry.endedAt)))
                continue;

            const normalized = {
                ...entry,
                startedAt: Number(entry.startedAt),
                endedAt: Number(entry.endedAt),
                peerId: Number(entry.peerId),
                dstId: Number(entry.dstId),
                forwardedPeerIds: Array.from(new Set((entry.forwardedPeerIds || []).map(Number).filter(Number.isFinite)))
            };

            const key = historyKey(normalized);
            if (callKeys.has(key))
                continue;

            callKeys.add(key);
            calls.push(normalized);
            changed = true;
        }

        if (!changed)
            return;

        calls.sort((first, second) => first.endedAt - second.endedAt);

        trimHistory();

        historyGeneration += 1;
        // Populate the initial sparklines, but do not rebuild hundreds of peer
        // cards after every completed call. Live TX/RX badges update separately.
        if (!document.querySelector("#topology-peer-list .topology-sparkline"))
            topology.schedulePeerRender();
        else
            scheduleSparkRender();
    }

    /** Calculate per-peer transmit and forwarded airtime split into fixed buckets. */
    function peerBuckets(peerId) {
        const end = Date.now();
        const start = end - sparkWindowMs;
        const step = sparkWindowMs / sparkBuckets;
        const transmit = new Array(sparkBuckets).fill(0);
        const forwarded = new Array(sparkBuckets).fill(0);
        for (let index = calls.length - 1; index >= 0; index -= 1) {
            const call = calls[index];
            if (call.endedAt < start)
                break;

            const isTransmitter = Number(call.peerId) === Number(peerId);
            const isForwarded = (call.forwardedPeerIds || []).some((id) => Number(id) === Number(peerId));
            if (!isTransmitter && !isForwarded)
                continue;

            const callStart = Math.max(start, call.startedAt);
            const callEnd = Math.min(end, call.endedAt);
            const first = Math.max(0, Math.floor((callStart - start) / step));
            const last = Math.min(sparkBuckets - 1, Math.floor((callEnd - start) / step));

            for (let bucket = first; bucket <= last; bucket += 1) {
                const bucketStart = start + bucket * step;
                const overlap = Math.max(0, Math.min(callEnd, bucketStart + step) - Math.max(callStart, bucketStart));
                if (isTransmitter)
                    transmit[bucket] += overlap;
                if (isForwarded)
                    forwarded[bucket] += overlap;
            }
        }

        const normalize = (values) => values.map((value) => Math.sqrt(Math.min(1, value / step)));
        return {
            transmit: normalize(transmit),
            forwarded: normalize(forwarded)
        };
    }

    topology.registerEffect("callStart", (call) => {
        const key = liveKey(call);
        if (!liveStarts.has(key))
            liveStarts.set(key, Date.now());
    });

    topology.registerEffect("callEnd", (call, routes) => {
        const key = liveKey(call);
        const endedAt = Date.now();
        const durationMs = Number(call.duration) > 0 ? Number(call.duration) * 1000 : 0;
        const startedAt = Number(call.startedAt) || liveStarts.get(key) || (durationMs ? endedAt - durationMs : endedAt);
        const forwardedPeerIds = Array.from(new Set((routes || []).map((route) => route.nodes?.at(-1))
            .filter((node) => node && !["core", "site"].includes(node.kind))
            .map((node) => Number(node.id)).filter(Number.isFinite)));
        liveStarts.delete(key);
        addHistory([{
            ...call,
            startedAt,
            endedAt,
            durationMs: Math.max(0, endedAt - startedAt),
            forwardedPeerIds
        }]);
    });

    fetch(`${topology.rootPath}/stream/topology/history`, {
        cache: "no-store"
    }).then((response) => response.ok ? response.json() : null)
        .then((body) => addHistory(body?.calls))
        .catch(() => {});

    // ------------------------------------------------------------------
    // Per-peer airtime sparklines
    // ------------------------------------------------------------------

    let renderedGeneration = -1;
    /** Render current transmit and forwarded airtime on all visible peer cards. */
    function renderSparklines() {
        for (const card of document.querySelectorAll("#topology-peer-list .topology-peer-card[data-peer-id]")) {
            const values = peerBuckets(Number(card.dataset.peerId));
            const points = (entries) => entries.map((value, index) => `${(index / (sparkBuckets - 1) * 100).toFixed(1)},${(15 - value * 14).toFixed(1)}`).join(" ");
            let row = card.querySelector(".topology-sparkline");
            if (!row) {
                row = document.createElement("span");
                row.className = "topology-sparkline";
                card.appendChild(row);
            }
            row.innerHTML = `<small>Airtime 10m</small><svg viewBox="0 0 100 16" preserveAspectRatio="none" role="img" aria-label="Transmit airtime in orange and forwarded airtime in blue"><polyline class="topology-sparkline-rx" points="${points(values.forwarded)}"/><polyline class="topology-sparkline-tx" points="${points(values.transmit)}"/></svg>`;
        }
        renderedGeneration = historyGeneration;
    }

    /** Coalesce completed calls into one lightweight sparkline refresh. */
    function scheduleSparkRender() {
        if (sparkRenderTimer !== null)
            return;
        sparkRenderTimer = setTimeout(() => {
            sparkRenderTimer = null;
            renderSparklines();
        }, 2500);
    }

    topology.registerEffect("roster", () => {
        if (renderedGeneration === historyGeneration && document.querySelector(".topology-sparkline"))
            return;
        renderSparklines();
    });

    // ------------------------------------------------------------------
    // Completed-call route trails
    // ------------------------------------------------------------------

    const trails = [];
    const trailLifetimeMs = 15000;
    topology.registerEffect("callEnd", (call, routes) => {
        if (document.hidden || !routes?.length)
            return;

        const durationSeconds = Math.max(0, Number(call.duration) || 0);
        const paths = routes.flatMap((route) => route.nodes.slice(1).flatMap((node, index) => {
            const previous = route.nodes[index];
            const trunk = ["core", "neighbor"].includes(previous.kind) && ["core", "neighbor"].includes(node.kind);
            return trunk ? [] : [{ids: [previous.id, node.id], nodes: null}];
        }));
        if (!paths.length)
            return;

        trails.push({
            endedAt: performance.now(),
            intensity: Math.min(1, .3 + .7 * Math.log1p(durationSeconds) / Math.log1p(120)),
            paths,
            signature: null,
            renderPath: null
        });

        while (trails.length > 60)
            trails.shift();
    });

    topology.registerEffect("frameUnder", (ctx, timestamp) => {
        const state = topology.state;
        for (let index = trails.length - 1; index >= 0; index -= 1) {
            const trail = trails[index];
            const age = timestamp - trail.endedAt;
            if (age >= trailLifetimeMs) {
                trails.splice(index, 1);
                continue;
            }

            const fade = 1 - age / trailLifetimeMs;
            if (trail.signature !== state.topologySignature) {
                trail.renderPath = typeof Path2D === "function" ? new Path2D() : null;
                for (const path of trail.paths) {
                    const endpoints = path.ids.map((id) => state.byId.get(id)).filter(Boolean);
                    path.nodes = endpoints.length > 1 ? topology.curvedPathPoints(endpoints) : null;
                    if (!trail.renderPath || !path.nodes)
                        continue;
                    trail.renderPath.moveTo(path.nodes[0].x, path.nodes[0].y);
                    for (const node of path.nodes.slice(1))
                        trail.renderPath.lineTo(node.x, node.y);
                }
                trail.signature = state.topologySignature;
            }

            const alpha = trail.intensity * fade * fade * .22;
            if (trail.renderPath) {
                ctx.save();
                ctx.strokeStyle = topology.colors.origin;
                ctx.lineWidth = 4.5 / state.camera.zoom;
                ctx.globalAlpha = alpha;
                ctx.stroke(trail.renderPath);
                ctx.restore();
                continue;
            }

            for (const path of trail.paths) {
                if (path.nodes)
                    topology.drawPolyline(path.nodes, topology.colors.origin, 4.5 / state.camera.zoom, alpha, false);
            }
        }
        return trails.length > 0;
    });

    // ------------------------------------------------------------------
    // Explicit snapshot alerts
    // ------------------------------------------------------------------

    let previousCollisions = null;
    let alert = null;
    topology.registerEffect("snapshot", (snapshot) => {
        const collisions = Number(snapshot.stats?.totalCallCollisions);
        if (!Number.isFinite(collisions))
            return;

        if (previousCollisions !== null && collisions > previousCollisions) {
            alert = {
                startedAt: performance.now(),
                count: collisions - previousCollisions,
                text: collisions - previousCollisions === 1 ? "CALL COLLISION" : `${collisions - previousCollisions} CALL COLLISIONS`
            };
        }

        previousCollisions = collisions;
    });

    topology.registerEffect("frameTop", (ctx, timestamp) => {
        if (!alert)
            return false;

        const age = timestamp - alert.startedAt;
        if (age >= 1800) {
            alert = null;
            return false;
        }

        const canvas = document.getElementById("topology-canvas");
        const core = topology.state.nodes.find((node) => node.kind === "core");
        if (!canvas || !core)
            return false;

        const x = (core.x - topology.state.camera.x) * topology.state.camera.zoom + canvas.clientWidth / 2;
        const y = (core.y - topology.state.camera.y) * topology.state.camera.zoom + canvas.clientHeight / 2;
        const fade = Math.min(1, (1800 - age) / 500);
        ctx.save();

        if (!topology.reducedMotion && age < 900) {
            const progress = age / 900;
            ctx.strokeStyle = "#fb7185";
            ctx.globalAlpha = (1 - progress) * .8;
            ctx.lineWidth = 4 * (1 - progress) + 1;
            ctx.beginPath();
            ctx.arc(x, y, 25 + progress * Math.hypot(canvas.clientWidth, canvas.clientHeight) * .45, 0, Math.PI * 2);
            ctx.stroke();
        }

        ctx.font = "700 13px ui-monospace, monospace";
        const width = ctx.measureText(alert.text).width;
        ctx.globalAlpha = fade;
        ctx.fillStyle = "rgba(23,23,23,.92)";
        ctx.strokeStyle = "#fb7185";
        ctx.lineWidth = 1;
        ctx.beginPath();
        ctx.roundRect(x - width / 2 - 9, y - 55, width + 18, 25, 4);
        ctx.fill();
        ctx.stroke();
        ctx.fillStyle = "#fb7185";
        ctx.textAlign = "center";
        ctx.fillText(alert.text, x, y - 38);
        ctx.restore();
        return true;
    });
}());

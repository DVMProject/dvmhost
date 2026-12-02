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
 * @file topology.js
 * @brief Renders the public DVM FNE, peer, site, and active-call topology.
 *
 * REST snapshots provide the spanning tree, peer inventory, talkgroup policy,
 * affiliations, and grants. Sanitized SysView updates provide channel state for
 * trunked-site construction and transmit/receive activity. Layout coordinates
 * use an unscaled world space; the camera transforms them to canvas pixels.
 * Peer identifiers remain internal and are used only for correlation, policy,
 * routing, and selection.
 */
"use strict";
(function () {
    const app = document.getElementById("topology-app");
    if (!app) return;
    const rootPath = String(app.dataset.rootPath || "").replace(/\/$/, "");
    const backgroundCanvas = document.getElementById("topology-background");
    const backgroundCtx = backgroundCanvas.getContext("2d");
    const canvas = document.getElementById("topology-canvas");
    const ctx = canvas.getContext("2d");
    const fpsCounter = document.getElementById("topology-fps");
    const cameraStorageKey = `dvmmgmt-topology-camera:${location.pathname}`;
    const animationStorageKey = `dvmmgmt-topology-animation:${location.pathname}`;
    const reducedMotion = matchMedia("(prefers-reduced-motion: reduce)").matches;
    const touchCapable = navigator.maxTouchPoints > 0 || matchMedia("(pointer: coarse)").matches;
    const trafficModes = ["DMR", "P25", "NXDN", "P25P2", "ANALOG", "UNKNOWN"];
    const trafficModeColors = ["#F5B942", "#42C8F5", "#B58AF5", "#69D391", "#F58278", "#A8B0BA"];
    const maxVisibleTrafficPulses = 160;
    const trafficBurstSpacing = 72;
    const pingBurstSpacingMs = 40;
    const pingPulseSpeed = 720;
    const trunkPingPulseSpeed = 720;
    const trafficPulseSpeed = 180;
    const trunkRevealSpeed = 260;
    const colors = {
        core: "#fb923c",
        peer: "#6ee7b7",
        console: "#c084fc",
        neighbor: "#f59e0b",
        site: "#9ca3af",
        control: "#67e8f9",
        channel: "#6ee7b7",
        origin: "#fb923c",
        receive: "#60a5fa",
        link: "#a1a1aa",
        orbit: "#71717a",
        fneOrbit: "#d97706",
        originTrack: "#8f5538",
        receiveTrack: "#3f607c",
        dim: "#a1a1aa"
    };
    let fpsWindowStartedAt = null;
    let fpsWindowFrames = 0;
    let pendingRestSnapshot = null;
    let applyingRestSnapshot = false;
    let snapshotWorker = null;
    let restStream = null;
    let restFallbackTimer = null;
    let pendingChannelSnapshot = null;
    const pendingChannelUpdates = new Map();
    let channelUpdateTimer = null;
    let trafficFlowRenderTimer = null;
    let renderFrame = null;
    let backgroundDirty = true;
    let animationMode = "fancy";
    const trafficPulseSprites = new Map();
    const pathMetricsCache = new WeakMap();
    const trunkRevealStates = new Map();

    try {
        animationMode = localStorage.getItem(animationStorageKey) === "minimal" ? "minimal" : "fancy";
    } catch (_) {}

    try {
        snapshotWorker = new Worker(`${rootPath}/static/js/topology-snapshot-worker.js`);
    } catch (_) {
        snapshotWorker = null;
    }

    /** Shared mutable state owned by this module's layout and animation loops. */
    const state = {
        snapshot: null,
        nodes: [],
        links: [],
        orbits: [],
        byId: new Map(),
        calls: new Map(),
        routingGrants: null,
        affiliations: new Map(),
        sourcePeers: new Map(),
        talkgroupRules: new Map(),
        channelTiles: new Map(),
        channelStatusByNodeId: new Map(),
        grants: new Map(),
        selectedGrant: null,
        previousPings: new Map(),
        pulses: [],
        pendingPulses: [],
        selected: null,
        expandedSite: null,
        camera: {
            x: 0,
            y: 0,
            zoom: 1
        },
        savedCamera: null,
        topologySignature: "",
        layoutDataSignature: "",
        grantRenderSignature: "",
        channelTrafficSignature: "",
        trafficFlows: null,
        trafficFlowsDirty: false,
        simplifiedTrafficPaths: null,
        backgroundPaths: null,
        nodeRenderPaths: null,
        activityRenderCache: null,
        sysViewChannelsLive: false,
        recentCallEnds: new Map(),
        lastRestSnapshotAt: 0,
        restStreamConnected: false,
        restApiOnline: null,
        sysViewSocketConnected: false,
        sysViewState: "connecting",
        ignoreResizeUntil: 0,
        bounds: null,
        dragging: false,
        zooming: false,
        moved: false,
        pointer: null,
        lastAnimationTimestamp: null,
        trafficDistance: 0,
        dashDistance: 0
    };

    /** Return whether the full set of animated topology effects is enabled. */
    const fancyAnimations = () => animationMode === "fancy";

    /** Apply and persist the selected animation detail. */
    function setAnimationMode(mode) {
        animationMode = mode === "minimal" ? "minimal" : "fancy";
        app.dataset.animationMode = animationMode;
        for (const button of document.querySelectorAll("#topology-animation-mode [data-animation-mode]"))
            button.setAttribute("aria-pressed", String(button.dataset.animationMode === animationMode));

        if (animationMode === "minimal") {
            state.pulses = [];
            state.pendingPulses = [];
        }
        state.lastAnimationTimestamp = null;
        try {
            localStorage.setItem(animationStorageKey, animationMode);
        } catch (_) {}
        requestRender();
    }

    /** Stable extension points used by optional topology effects. */
    const effects = {
        snapshot: [],
        roster: [],
        callStart: [],
        callEnd: [],
        frameUnder: [],
        frameOver: [],
        frameTop: []
    };

    /** Run one extension point without allowing a visual effect to stop topology. */
    function runEffects(name, ...args) {
        let active = false;
        for (const effect of effects[name]) {
            try {
                active = effect(...args) === true || active;
            } catch (error) {
                console.error(`Topology ${name} effect failed`, error);
            }
        }
        return active;
    }

    /** Coalesce state changes into one browser paint. */
    function requestRender() {
        if (renderFrame === null)
            renderFrame = requestAnimationFrame(draw);
    }

    /** Invalidate the camera-dependent structural layer and request a paint. */
    function requestStructuralRender() {
        backgroundDirty = true;
        requestRender();
    }

    /** Register an optional topology effect. */
    function registerEffect(name, effect) {
        if (!effects[name] || typeof effect !== "function") throw new TypeError(`Unknown topology effect: ${name}`);
        effects[name].push(effect);
    }

    // ---------------------------------------------------------------------
    // Data normalization
    // ---------------------------------------------------------------------

    /** Return an array from a direct value or the first matching object key. */
    const list = (value, keys) => {
        if (Array.isArray(value)) return value;
        for (const key of keys)
            if (value && Array.isArray(value[key])) return value[key];
        return [];
    };
    const peerId = (peer) => Number(peer.peerId ?? peer.id ?? 0);
    const peerName = (peer) => String(peer.config?.identity || peer.identity || peer.peerAlias || peer.alias || "Peer");
    const escapeHtml = (value) => String(value ?? "").replace(/[&<>"']/g, (ch) => `&#${ch.charCodeAt(0)};`);
    const callKey = (call) => String(call.streamId ?? `${call.peerId}:${call.srcId}:${call.dstId}`);
    const grantKey = (grant) => [grant.peerId ?? "", grant.srcId ?? "", grant.dstId ?? grant.tgid ?? "", grant.streamId ?? ""].join(":");

    /** Determine whether an active call belongs to the selected grant filter. */
    const callMatchesGrant = (call, grant) => {
        if (!grant) return true;
        return (grant.streamId === undefined || call.streamId === undefined || String(grant.streamId) === String(call.streamId)) && Number(call.dstId ?? call.tgid) === Number(grant.dstId ?? grant.tgid) && (!grant.srcId || !call.srcId || Number(call.srcId) === Number(grant.srcId)) && (!grant.peerId || !call.peerId || Number(call.peerId) === Number(grant.peerId));
    };
    const enabled = (value) => value === true || value === 1 || ["true", "yes", "on", "1"].includes(String(value).toLowerCase());

    /** Extract the configured RFSS/site identity used to group site channels. */
    const siteIdentity = (peer) => {
        const match = peerName(peer).match(/^\s*(\d{1,3})-([0-9a-f]{1,2})(?=\s|[-_:]|$)/i);
        return match ? {
            key: `${Number(match[1])}-${match[2].toUpperCase().padStart(2, "0")}`,
            label: `Site ${Number(match[1])}-${match[2].toUpperCase().padStart(2, "0")}`
        } : null;
    };
    const isControlPeer = (peer) => ["dmrTSCCEnable", "dmrCC", "p25CtrlEnable", "p25CC", "nxdnCtrlEnable", "nxdnCC"].some((key) => enabled(peer.config?.[key]));
    const peerKind = (peer) => peer.topologyRole === "control" ? "control" : peer.topologyRole === "channel" ? "channel" : enabled(peer.config?.consolePeer) || enabled(peer.stat?.isConsole) ? "console" : "peer";
    const controlCapable = (payload) => ["dmrTSCCEnable", "p25CtrlEnable", "nxdnCtrlEnable"].some((key) => enabled(payload?.[key]));
    const enhancedVoice = (payload) => controlCapable(payload) && !["dmrCC", "p25CC", "nxdnCC"].some((key) => enabled(payload?.[key]));

    /** Resolve a stable site key, preferring explicit SysView RFSS/site data. */
    const sysViewSiteIdentity = (payload, peer) => {
        const rfss = Number(payload?.p25RfssId);
        const site = Number(payload?.siteId);
        if (rfss > 0 && site > 0) return {
            key: `${rfss}-${site}`,
            label: `Site ${rfss.toString(16).toUpperCase()}-${site.toString(16).toUpperCase().padStart(2, "0")}`
        };
        const identity = siteIdentity(peer);
        return identity || {
            key: `CC-${peerId(peer)}`,
            label: "Trunked Site"
        };
    };
    let cameraSaveTimer = null;
    let zoomSettleTimer = null;
    let nodePathRebuildGeneration = 0;
    let channelLayoutTimer = null;
    let peerRenderTimer = null;
    let peerActivityTimer = null;
    let backgroundPanX = 0;
    let backgroundPanY = 0;
    let backgroundPanCommitPending = false;
    const activePointers = new Map();
    let pinchGesture = null;

    // ---------------------------------------------------------------------
    // Camera persistence
    // ---------------------------------------------------------------------

    /**
     * Load a validated camera position from browser storage.
     * @returns {{x: number, y: number, zoom: number, signature: string}|null}
     */
    function loadCamera() {
        try {
            const saved = JSON.parse(localStorage.getItem(cameraStorageKey) || "null");
            if (!saved || !Number.isFinite(saved.x) || !Number.isFinite(saved.y) || !Number.isFinite(saved.zoom))
                return null;
            if (saved.zoom < .1 || saved.zoom > 4 || typeof saved.signature !== "string")
                return null;

            return saved;
        } catch (_) {
            return null;
        }
    }

    /** Persist the camera after a topology signature has been established. */
    function persistCamera() {
        if (!state.topologySignature)
            return;

        try {
            localStorage.setItem(cameraStorageKey, JSON.stringify({
                x: state.camera.x,
                y: state.camera.y,
                zoom: state.camera.zoom,
                signature: state.topologySignature
            }));
        } catch (_) {
            /* Browser storage may be disabled. */
        }
    }

    /** Debounce writes caused by continuous pan and zoom input. */
    function scheduleCameraSave() {
        clearTimeout(cameraSaveTimer);
        cameraSaveTimer = setTimeout(persistCamera, 120);
    }

    /** Rebuild zoom-dependent native node paths outside the active interaction frame. */
    function scheduleNodePathRebuild() {
        state.zooming = true;
        clearTimeout(zoomSettleTimer);
        const generation = ++nodePathRebuildGeneration;
        zoomSettleTimer = setTimeout(() => {
            const rebuild = () => {
                if (generation !== nodePathRebuildGeneration)
                    return;
                state.nodeRenderPaths = null;
                cachedNodeRenderPaths();
                state.simplifiedTrafficPaths = null;
                state.zooming = false;
                requestRender();
            };
            if (typeof requestIdleCallback === "function")
                requestIdleCallback(rebuild, {timeout: 100});
            else
                setTimeout(rebuild, 0);
        }, 60);
    }

    /** Move the cached structural layer with the compositor during mouse panning. */
    function previewStructuralPan(dx, dy) {
        backgroundPanX += dx;
        backgroundPanY += dy;
        backgroundCanvas.style.transform = `translate3d(${backgroundPanX}px, ${backgroundPanY}px, 0)`;
    }

    /** Commit a compositor pan to the canvas and discard its temporary transform. */
    function finishStructuralPan() {
        backgroundCanvas.style.willChange = "";
        if (backgroundPanX === 0 && backgroundPanY === 0)
            return;

        backgroundPanCommitPending = true;
        requestStructuralRender();
    }
    state.savedCamera = loadCamera();

    // ---------------------------------------------------------------------
    // Topology layout
    // ---------------------------------------------------------------------

    /**
     * Flatten nested spanning-tree entries into a system lookup map.
     * @param {Array<object>} nodes Nested FNE entries.
     * @param {number|null} parent Parent FNE identifier.
     * @param {number} depth Current tree depth.
     * @param {Map<number, object>} output Destination map.
     */
    function flattenTree(nodes, parent, depth, output) {
        // skip entries without a valid identifier, then recurse into their children
        for (const raw of nodes) {
            const id = Number(raw.id ?? raw.peerId ?? 0);
            if (!id)
                continue;
            output.set(id, {
                id,
                parent,
                depth,
                raw,
                name: String(raw.identity || raw.name || "FNE"),
                children: [],
                peers: [],
                footprint: 100
            });

            flattenTree(list(raw.children, ["children"]), id, depth + 1, output);
        }
    }

    /** Return the radius required to maintain an approximate world-space gap. */
    function minimumRingRadius(itemCount, minimumArcGap) {
        return itemCount > 1 ? itemCount * minimumArcGap / (Math.PI * 2) : 0;
    }

    /** Return the preferred gap between adjacent nodes for an orbit type. */
    function ringNodeGap(ringKind) {
        if (ringKind === "channel")
            return 38;

        if (ringKind === "peer")
            return 48;

        return 44;
    }

    /** Place peer-like items on one complete, density-aware circular orbit. */
    function distributeRing(items, center, radius, parentId, nodes, links, byId, orbits, ringKind) {
        if (!items.length)
            return;

        const expandedRadius = Math.max(radius, minimumRingRadius(items.length, ringNodeGap(ringKind)));
        orbits.push({
            x: center.x,
            y: center.y,
            radius: expandedRadius,
            kind: ringKind
        });

        items.forEach((item, index) => {
            const angle = -Math.PI / 2 + (Math.PI * 2 * index) / items.length;
            const kind = peerKind(item);
            const nodeId = item.topologyId ?? peerId(item);
            const node = {
                id: nodeId,
                name: peerName(item),
                kind,
                parent: parentId,
                raw: item,
                x: center.x + Math.cos(angle) * expandedRadius,
                y: center.y + Math.sin(angle) * expandedRadius,
                r: kind === "console" ? 8 : 7
            };
            nodes.push(node);
            byId.set(node.id, node);
            links.push({
                from: center,
                to: node,
                kind: ringKind
            });
        });
    }

    /** Place a site's control and voice channels on concentric rings. */
    function distributeSiteChannels(items, center, parentId, nodes, links, byId, orbits) {
        const perRing = 16;

        // place up to 16 channels on each ring, starting at radius 56 and spacing rings 52 units apart
        for (let ring = 0; ring < Math.ceil(items.length / perRing); ring += 1) {
            const channels = items.slice(ring * perRing, (ring + 1) * perRing);
            distributeRing(channels, center, 56 + ring * 52, parentId, nodes, links, byId, orbits, "channel");
        }
    }

    /** Return the outer radius occupied by a site with the given channel count. */
    function siteChannelExtent(channelCount) {
        if (!channelCount)
            return 28;

        const outerRingCount = channelCount % 16 || 16;
        const outerRing = Math.ceil(channelCount / 16) - 1;
        const radius = Math.max(56 + outerRing * 52, minimumRingRadius(outerRingCount, ringNodeGap("channel")));
        return radius + 30;
    }

    /**
     * Count advertised VCs. Conventional and enhanced-voice hosts count as a
     * single VC even when SysView does not expose a separate virtual tile.
     */
    function siteVoiceChannelCount(site) {
        const channels = site.peers.filter((peer) => peer.topologyRole === "channel").length;
        if (channels)
            return channels;

        const singleChannelSite = site.peers.some((peer) => enabled(peer.config?.conventionalPeer) || enhancedVoice(peer.channelStatus || peer.config));
        return singleChannelSite ? 1 : Math.max(0, site.peers.length - 1);
    }

    /** Return whether a large site's hidden VC constellation is expanded. */
    function siteIsExpanded(siteId) {
        return state.expandedSite === siteId;
    }

    /** Return the outer radius required by a loose-peer circle or spiral. */
    function peerSpiralExtent(peerCount) {
        if (!peerCount)
            return 0;
        if (peerCount <= 12)
            return Math.max(76, minimumRingRadius(peerCount, ringNodeGap("peer")));

        const radialStep = 4.8 + Math.min(4, peerCount / 30);
        return 72 + radialStep * Math.max(0, peerCount - 1) * .82;
    }

    /** Return collision padding between an FNE and each child-system footprint. */
    function childFneRingGap(systemId, rootId, hasPreviousRing) {
        if (String(systemId) === String(rootId))
            return hasPreviousRing ? 72 : 96;
        return hasPreviousRing ? 120 : 150;
    }

    /** Place loose peers on a circle, expanding to a spiral for dense groups. */
    function distributeSpiral(items, center, parentId, nodes, links, byId, orbits) {
        if (!items.length)
            return;
        if (items.length <= 12) {
            distributeRing(items, center, 76, parentId, nodes, links, byId, orbits, "peer");
            return;
        }

        const startRadius = 72;
        const angleStep = .82;
        const radialStep = 4.8 + Math.min(4, items.length / 30);
        const maxAngle = Math.max(Math.PI * 2, (items.length - 1) * angleStep);
        orbits.push({
            x: center.x,
            y: center.y,
            kind: "spiral",
            startRadius,
            radialStep,
            maxAngle
        });

        items.forEach((peer, index) => {
            const angle = -Math.PI / 2 + index * angleStep;
            const radius = startRadius + radialStep * index * angleStep;
            const kind = peerKind(peer);
            const node = {
                id: peerId(peer),
                name: peerName(peer),
                kind,
                parent: parentId,
                raw: peer,
                x: center.x + Math.cos(angle) * radius,
                y: center.y + Math.sin(angle) * radius,
                r: kind === "console" ? 8 : 7
            };

            nodes.push(node);
            byId.set(node.id, node);
            links.push({
                from: center,
                to: node,
                kind: "peer"
            });
        });
    }

    /**
     * Group a system's peers into loose peers and trunked-site constellations.
     * SysView virtual channels receive topology-only IDs and retain their
     * controlling physical peer ID in `routePeerId` for policy evaluation.
     */
    function distributePeers(system, center, nodes, links, byId, orbits) {
        if (!system.peers.length)
            return;

        const candidates = new Map();
        const loosePeers = [];
        const assigned = new Set();
        const peersById = new Map(system.peers.map((peer) => [peerId(peer), peer]));

        // build a peer lookup for channel association and track peers already
        for (const tile of state.channelTiles.values()) {
            const payload = tile.payload || {};
            const controlId = Number(tile.peerId);
            if (Number(tile.uniqueId) !== controlId || !controlCapable(payload) || !peersById.has(controlId))
                continue;

            const controlPeer = peersById.get(controlId);
            const identity = sysViewSiteIdentity(payload, controlPeer);
            const sitePeers = [{
                ...controlPeer,
                topologyRole: "control",
                channelStatus: payload
            }];

            const channelIds = new Set();

            // add each unique voice channel associated with this control peer
            for (const channelTile of state.channelTiles.values()) {
                if (Number(channelTile.peerId) !== controlId || Number(channelTile.uniqueId) === controlId)
                    continue;

                const channelPayload = channelTile.payload || {};
                const channelPeerId = Number(channelPayload.peerId);
                const channelKey = channelPeerId || `vc:${controlId}:${channelTile.uniqueId}`;
                if (channelIds.has(channelKey))
                    continue;

                const channelPeer = peersById.get(channelPeerId) || {
                    topologyId: channelKey,
                    config: {
                        identity: `VC ${channelPayload.channelId ?? "—"}-${channelPayload.channelNo ?? "—"}`
                    },
                    virtualChannel: !channelPeerId,
                    routePeerId: controlId
                };

                sitePeers.push({
                    ...channelPeer,
                    topologyRole: "channel",
                    channelStatus: channelPayload
                });
                channelIds.add(channelKey);

                if (channelPeerId)
                    assigned.add(channelPeerId);
            }

            // RFSS/site is advertised site metadata and may be duplicated by
            // independent physical sites. The control peer identifies the
            // site instance and owns its associated SysView channel records.
            const siteKey = `${identity.key}:${controlId}`;
            candidates.set(siteKey, {
                ...identity,
                key: siteKey,
                peers: sitePeers,
                sysView: true
            });

            assigned.add(controlId);
        }

        // group unassigned control peers with their voice channels
        for (const controlPeer of system.peers) {
            if (assigned.has(peerId(controlPeer)))
                continue;

            const channelPeers = (Array.isArray(controlPeer.voiceChannels) ? controlPeer.voiceChannels : []).map(Number).map((id) => peersById.get(id)).filter(Boolean);
            if (!channelPeers.length)
                continue;

            const identity = siteIdentity(controlPeer);
            const key = identity?.key || `CC-${peerId(controlPeer)}`;
            const label = identity?.label || "Trunked Site";

            candidates.set(key, {
                key,
                label,
                peers: [{
                    ...controlPeer,
                    topologyRole: "control"
                }, ...channelPeers.map((peer) => ({
                    ...peer,
                    topologyRole: "channel"
                }))]
            });

            assigned.add(peerId(controlPeer));
            channelPeers.forEach((peer) => assigned.add(peerId(peer)));
        }

        // group remaining peers by site identity; peers without site metadata stay loose
        for (const peer of system.peers) {
            if (assigned.has(peerId(peer)))
                continue;

            const site = siteIdentity(peer);
            if (!site) {
                loosePeers.push(peer);
                continue;
            }
            const group = candidates.get(site.key) || {
                ...site,
                peers: []
            };

            group.peers.push(peer);
            candidates.set(site.key, group);
        }

        const sites = [];

        // keep multi-peer sites and control peers grouped; place single non-control peers in the spiral
        for (const group of candidates.values()) {
            if (group.sysView || group.peers.length > 1 || group.peers.some(isControlPeer)) {
                const peers = group.peers.map((peer) => peer.topologyRole ? peer : {
                    ...peer,
                    topologyRole: isControlPeer(peer) ? "control" : "channel"
                });

                sites.push({
                    ...group,
                    peers
                });
            }
            else
                loosePeers.push(...group.peers);
        }

        const spiralExtent = peerSpiralExtent(loosePeers.length);

        distributeSpiral(loosePeers, center, system.id, nodes, links, byId, orbits);
        sites.sort((a, b) => a.key.localeCompare(b.key));

        const siteExtents = sites.map((site) => {
            const siteId = `site:${system.id}:${site.key}`;
            const channelCount = siteVoiceChannelCount(site);
            return siteChannelExtent(channelCount > 10 && !siteIsExpanded(siteId) ? 1 : site.peers.length);
        });

        const largestSiteExtent = Math.max(0, ...siteExtents);
        const sitesPerRing = Math.max(1, Math.min(8, Math.floor((Math.PI * 2 * Math.max(116, spiralExtent + largestSiteExtent + 52)) / Math.max(120, largestSiteExtent * 2 + 34))));

        // place sites on concentric rings, sizing each ring to fit its sites
        for (let ring = 0; ring < Math.ceil(sites.length / sitesPerRing); ring += 1) {
            const start = ring * sitesPerRing;
            const ringSites = sites.slice(start, start + sitesPerRing);
            const ringExtents = siteExtents.slice(start, start + sitesPerRing);
            const ringCircumference = ringExtents.reduce((sum, extent) => sum + extent * 2 + 34, 0);
            const radius = Math.max(116, spiralExtent + largestSiteExtent + 52, ringCircumference / (Math.PI * 2)) + ring * (largestSiteExtent * 2 + 72);

            orbits.push({
                x: center.x,
                y: center.y,
                radius,
                kind: "site"
            });

            let angularCursor = 0;
            ringSites.forEach((site, index) => {
                const angularWeight = ringExtents[index] * 2 + 34;
                const angle = -Math.PI / 2 + Math.PI * 2 * (angularCursor + angularWeight / 2) / ringCircumference + ring * .2;
                angularCursor += angularWeight;
                const siteId = `site:${system.id}:${site.key}`;
                const channelCount = siteVoiceChannelCount(site);
                const expanded = channelCount <= 10 || siteIsExpanded(siteId);
                const siteNode = {
                    id: siteId,
                    name: site.label,
                    kind: "site",
                    parent: system.id,
                    memberIds: site.peers.map((peer) => peer.topologyId ?? peerId(peer)),
                    channelCount,
                    expanded,
                    x: center.x + Math.cos(angle) * radius,
                    y: center.y + Math.sin(angle) * radius,
                    r: 12
                };
                nodes.push(siteNode);
                byId.set(siteId, siteNode);
                links.push({
                    from: center,
                    to: siteNode,
                    kind: "site"
                });

                const displayedPeers = expanded ? site.peers : site.peers.filter((peer) => peer.topologyRole !== "channel");
                distributeSiteChannels(displayedPeers, siteNode, siteId, nodes, links, byId, orbits);
            });
        }
    }

    /**
     * Recursively calculate space required by an FNE and its descendants.
     * Each child FNE owns a separate concentric ring, so its footprint includes
     * all preceding child rings and their constellation radii.
     * @returns {number} Required radius in world-space units.
     */
    function calculateFootprints(systemId, systems, rootId) {
        const system = systems.get(systemId);
        const siteKeys = new Set(system.peers.map(siteIdentity).filter(Boolean).map((site) => site.key));

        // include peers with voice channels as sites in the footprint
        for (const peer of system.peers)
            if (Array.isArray(peer.voiceChannels) && peer.voiceChannels.length) siteKeys.add(`CC-${peerId(peer)}`);

        const systemPeerIds = new Set(system.peers.map(peerId));

        // include control-capable peers with channel tiles as sites in the footprint
        for (const tile of state.channelTiles.values())
            if (Number(tile.uniqueId) === Number(tile.peerId) && systemPeerIds.has(Number(tile.peerId)) && controlCapable(tile.payload)) siteKeys.add(`SV-${tile.peerId}`);

        const peerRadius = system.peers.length ? peerSpiralExtent(system.peers.length) + 52 : 72;
        const channelCounts = [];

        // count channel tiles for each control-capable peer to size its site footprint
        for (const tile of state.channelTiles.values()) {
            if (Number(tile.uniqueId) !== Number(tile.peerId) || !systemPeerIds.has(Number(tile.peerId)) || !controlCapable(tile.payload))
                continue;

            let count = 0;
            for (const channel of state.channelTiles.values())
                if (Number(channel.peerId) === Number(tile.peerId)) count += 1;

            channelCounts.push(count);
        }

        const selectedSiteInSystem = String(state.expandedSite || "").startsWith(`site:${system.id}:`);
        const visibleSiteExtent = (count) => siteChannelExtent(count > 11 && !selectedSiteInSystem ? 1 : count);
        const largestSiteExtent = Math.max(0, ...channelCounts.map(visibleSiteExtent), ...system.peers.filter((peer) => Array.isArray(peer.voiceChannels) && peer.voiceChannels.length).map((peer) => visibleSiteExtent(peer.voiceChannels.length + 1)));
        const effectiveSiteExtent = Math.max(92, largestSiteExtent);
        const sitesPerRing = Math.max(1, Math.min(8, Math.floor((Math.PI * 2 * Math.max(116, peerRadius + effectiveSiteExtent)) / Math.max(120, effectiveSiteExtent * 2 + 34))));
        const siteRings = siteKeys.size ? Math.ceil(siteKeys.size / sitesPerRing) : 0;
        const siteRadius = siteRings ? Math.max(116, peerRadius + effectiveSiteExtent + 52) + Math.max(0, siteRings - 1) * (effectiveSiteExtent * 2 + 72) + effectiveSiteExtent : 0;
        const localRadius = Math.max(peerRadius, siteRadius);
        const childSizes = system.children.map((id) => calculateFootprints(id, systems, rootId));
        system.localRadius = localRadius;

        // reserve space for child systems arranged in successive rings beyond the local peer and site layout
        if (childSizes.length) {
            let ringRadius = localRadius;
            let previousSize = 0;
            let outerRadius = localRadius;
            for (const childSize of childSizes) {
                ringRadius += previousSize + childSize + childFneRingGap(systemId, rootId, previousSize > 0);
                outerRadius = Math.max(outerRadius, ringRadius + childSize);
                previousSize = childSize;
            }
            system.footprint = outerRadius;
        } else system.footprint = localRadius;

        return system.footprint;
    }

    /** Recursively materialize FNE nodes, child rings, peers, sites, and links. */
    function placeSystem(systemId, position, systems, nodes, links, byId, orbits, rootId) {
        const system = systems.get(systemId);
        let center = byId.get(systemId);
        if (!center) {
            center = {
                id: systemId,
                name: system.name,
                kind: systemId === rootId ? "core" : "neighbor",
                parent: system.parent,
                x: position.x,
                y: position.y,
                r: systemId === rootId ? 22 : 13,
                depth: system.depth
            };
            nodes.push(center);
            byId.set(systemId, center);
        } else {
            center.x = position.x;
            center.y = position.y;
        }

        distributePeers(system, center, nodes, links, byId, orbits);

        if (!system.children.length)
            return;

        const children = system.children.map((id) => systems.get(id));
        let ringRadius = system.localRadius;
        let previousSize = 0;
        const goldenAngle = Math.PI * (3 - Math.sqrt(5));

        children.forEach((child, index) => {
            ringRadius += previousSize + child.footprint + childFneRingGap(systemId, rootId, previousSize > 0);
            const angle = -Math.PI / 2 + index * goldenAngle;
            orbits.push({
                x: center.x,
                y: center.y,
                radius: ringRadius,
                kind: "fne"
            });
            const childPosition = {
                x: center.x + Math.cos(angle) * ringRadius,
                y: center.y + Math.sin(angle) * ringRadius
            };
            const childNode = {
                id: child.id,
                name: child.name,
                kind: "neighbor",
                parent: system.id,
                raw: child.peer || null,
                x: childPosition.x,
                y: childPosition.y,
                r: 13,
                depth: child.depth
            };
            nodes.push(childNode);
            byId.set(child.id, childNode);
            links.push({
                from: center,
                to: childNode,
                kind: "fne"
            });

            placeSystem(child.id, childPosition, systems, nodes, links, byId, orbits, rootId);
            previousSize = child.footprint;
        });
    }

    /**
     * Rebuild the complete world-space topology from the latest REST snapshot.
     * @param {object} snapshot Sanitized topology snapshot.
     * @param {boolean} autoFit Whether to restore or calculate the camera view.
     */
    function layout(snapshot, autoFit) {
        const peerItems = list(snapshot.peers, ["peers", "peerList"]);
        const peerStats = new Map(list(snapshot.stats, ["peerStats"]).map((item) => [peerId(item), item]));
        const treeRoots = list(snapshot.spanningTree, ["masterTree"]);
        const rootRaw = treeRoots[0] || {};
        const rootId = Number(snapshot.status?.peerId ?? rootRaw.id ?? 0);
        const systems = new Map();
        flattenTree(treeRoots, null, 0, systems);

        // ensure the local root exists even when the spanning tree is empty
        if (!systems.has(rootId)) systems.set(rootId, {
            id: rootId,
            parent: null,
            depth: 0,
            raw: rootRaw,
            name: String(rootRaw.identity || snapshot.status?.identity || "System FNE"),
            children: [],
            peers: [],
            footprint: 100
        });

        // link each system to its parent for recursive layout
        for (const system of systems.values())
            if (system.parent !== null && systems.has(system.parent)) systems.get(system.parent).children.push(system.id);

        // attach peers to matching systems or their requested parent, falling back to the root
        for (const peer of peerItems) {
            const id = peerId(peer);
            if (!id || id === rootId)
                continue;

            // attach peer data to an existing system node when IDs match
            if (systems.has(id)) {
                systems.get(id).peer = {
                    ...peer,
                    stat: peerStats.get(id) || null
                };
                continue;
            }

            const requestedParent = Number(peer.parentPeerId ?? rootId);
            systems.get(systems.has(requestedParent) ? requestedParent : rootId).peers.push({
                ...peer,
                stat: peerStats.get(id) || null
            });
        }

        // sort children and peers by ID for deterministic layout
        for (const system of systems.values()) {
            system.children.sort((a, b) => a - b);
            system.peers.sort((a, b) => peerId(a) - peerId(b));
        }

        calculateFootprints(rootId, systems, rootId);
        const nodes = [];
        const links = [];
        const orbits = [];
        const byId = new Map();

        placeSystem(rootId, {
            x: 0,
            y: 0
        }, systems, nodes, links, byId, orbits, rootId);

        // build curved render paths for each link
        for (const link of links)
            link.renderNodes = curvedPathPoints([link.from, link.to]);

        state.nodes = nodes;
        state.links = links;
        state.orbits = orbits;
        state.byId = byId;
        state.bounds = calculateBounds(nodes);
        state.trafficFlows = null;
        state.simplifiedTrafficPaths = null;
        state.nodeRenderPaths = null;
        state.activityRenderCache = null;
        rebuildBackgroundPaths();
        state.topologySignature = nodes.map((node) => `${node.kind}:${node.id}:${node.parent ?? "root"}`).sort().join("|");
        document.getElementById("topology-empty").hidden = nodes.length > 1;
        // restore the saved camera for the same topology, or fit the network
        if (autoFit && state.savedCamera?.signature === state.topologySignature) {
            state.camera.x = state.savedCamera.x;
            state.camera.y = state.savedCamera.y;
            state.camera.zoom = state.savedCamera.zoom;
            state.ignoreResizeUntil = performance.now() + 1000;
        }
        else if (autoFit)
            fitNetwork();

        refreshChannelNodeState();
        renderPeers();
        requestStructuralRender();
    }

    /** Record current ping counters without generating synthetic call traffic. */
    function detectPingPulses() {
        const pendingPulses = [];

        for (const node of state.nodes) {
            if (!["peer", "console", "control", "channel", "neighbor"].includes(node.kind))
                continue;

            // SysView-only virtual channels share a controlling peer and do not
            // own an FNE ping counter. Only physical site members emit pulses.
            if (node.raw?.virtualChannel)
                continue;

            const current = Number(node.raw?.pingsReceived ?? node.raw?.stat?.pingsReceived);
            if (!Number.isFinite(current))
                continue;

            const previous = state.previousPings.get(node.id);

            if (fancyAnimations() && previous !== undefined && current > previous && !document.hidden && !isOnAir(node.id)) {
                const path = renderedPingPath(node);

                if (path.length > 1)
                    pendingPulses.push({path, speed: node.kind === "neighbor" ? trunkPingPulseSpeed : pingPulseSpeed});
            }

            state.previousPings.set(node.id, current);
        }

        // REST snapshots advance many counters together. Stagger each peer's
        // round trip so the update cannot create hundreds of glow draws in one frame.
        const now = performance.now();
        for (let index = 0; index < pendingPulses.length && state.pulses.length + state.pendingPulses.length <= 198; index += 1) {
            const {path, speed} = pendingPulses[index];
            const length = pathLength(path);
            const startedAt = now + index * pingBurstSpacingMs;
            const outbound = {nodes: path, color: colors.control, startedAt, length, speed, distance: 0, lastAt: null, completedAt: null};
            state.pendingPulses.push(outbound);
            state.pendingPulses.push({nodes: [...path].reverse(), color: colors.control, length, speed, distance: 0, lastAt: null, completedAt: null, follows: outbound, followDelay: 100});
        }
        if (pendingPulses.length)
            requestRender();
    }

    /** Calculate padded world bounds for a collection of rendered nodes. */
    function calculateBounds(nodes) {
        if (!nodes.length) return {
            minX: -100,
            maxX: 100,
            minY: -100,
            maxY: 100
        };

        return nodes.reduce((box, node) => ({
            minX: Math.min(box.minX, node.x - 90),
            maxX: Math.max(box.maxX, node.x + 90),
            minY: Math.min(box.minY, node.y - 55),
            maxY: Math.max(box.maxY, node.y + 55)
        }), {
            minX: Infinity,
            maxX: -Infinity,
            minY: Infinity,
            maxY: -Infinity
        });
    }

    /**
     * Center on the root and fit no more than its two nearest child-FNE rings.
     * The root's local peer and site constellation is always included.
     */
    function calculateNetworkFit() {
        const root = state.nodes.find((node) => node.kind === "core");
        if (!root)
            return null;

        const childFnes = state.nodes.filter((node) => node.kind === "neighbor" && node.parent === root.id).sort((first, second) => Math.hypot(first.x - root.x, first.y - root.y) - Math.hypot(second.x - root.x, second.y - root.y));
        const visibleFnes = childFnes.slice(0, 2);
        let focusRadius = visibleFnes.length ? Math.hypot(visibleFnes[visibleFnes.length - 1].x - root.x, visibleFnes[visibleFnes.length - 1].y - root.y) : 0;

        for (const node of state.nodes) {
            let current = node;
            let insideRootConstellation = true;
            const seen = new Set();

            // walk up the parent chain to check whether the node belongs to the root's local constellation
            while (current && current.id !== root.id && !seen.has(current.id)) {
                seen.add(current.id);
                if (current.kind === "neighbor") {
                    insideRootConstellation = false;
                    break;
                }
                current = state.byId.get(current.parent);
            }

            // include nodes in the root's local constellation in the fit radius
            if (insideRootConstellation && current?.id === root.id)
                focusRadius = Math.max(focusRadius, Math.hypot(node.x - root.x, node.y - root.y) + 70);
        }

        focusRadius = Math.max(130, focusRadius + 70);

        const availableWidth = Math.max(80, canvas.clientWidth - 80);
        const availableHeight = Math.max(80, canvas.clientHeight - 80);
        const zoom = Math.max(.1, Math.min(2.5, Math.min(availableWidth / (focusRadius * 2), availableHeight / (focusRadius * 2))));

        return {
            x: root.x,
            y: root.y,
            zoom
        };
    }

    /** Apply the root-focused network fit. */
    function fitNetwork() {
        const camera = calculateNetworkFit();
        if (!camera)
            return;

        state.camera.x = camera.x;
        state.camera.y = camera.y;
        state.camera.zoom = camera.zoom;
        scheduleNodePathRebuild();
        scheduleCameraSave();
        requestStructuralRender();
    }

    // ---------------------------------------------------------------------
    // Camera transforms and routing
    // ---------------------------------------------------------------------

    /** Convert canvas-relative pixel coordinates into world coordinates. */
    function screenToWorld(x, y) {
        return {
            x: (x - canvas.clientWidth / 2) / state.camera.zoom + state.camera.x,
            y: (y - canvas.clientHeight / 2) / state.camera.zoom + state.camera.y
        };
    }

    /** Zoom around a screen-space anchor while preserving its world position. */
    function zoomAt(factor, screenX, screenY) {
        const before = screenToWorld(screenX, screenY);
        state.camera.zoom = Math.max(.1, Math.min(4, state.camera.zoom * factor));

        const after = screenToWorld(screenX, screenY);
        state.camera.x += before.x - after.x;
        state.camera.y += before.y - after.y;

        scheduleNodePathRebuild();
        scheduleCameraSave();
        requestStructuralRender();
    }

    /** Return a node-to-root ancestry path while guarding against cycles. */
    function ancestors(node) {
        const result = [];
        const seen = new Set();
        let current = node;

        // walk up the parent chain, guarding against cycles
        while (current && !seen.has(current.id)) {
            result.push(current);
            seen.add(current.id);
            current = state.byId.get(current.parent);
        }

        return result;
    }

    /** Concatenate sampled links from a node to its directly owning FNE. */
    function renderedPingPath(node) {
        const chain = [node];
        const seen = new Set([node.id]);
        let current = node;

        // walk up the parent chain until reaching a core or neighbor, guarding against cycles
        while (current?.parent !== null && current?.parent !== undefined) {
            const parent = state.byId.get(current.parent);
            if (!parent || seen.has(parent.id))
                break;

            chain.push(parent);
            seen.add(parent.id);

            if (["core", "neighbor"].includes(parent.kind))
                break;
            current = parent;
        }

        const points = [];
        for (let index = 0; index < chain.length - 1; index += 1) {
            const from = chain[index];
            const to = chain[index + 1];
            const link = state.links.find((candidate) =>
                (candidate.from.id === from.id && candidate.to.id === to.id) ||
                (candidate.from.id === to.id && candidate.to.id === from.id));

            if (!link)
                continue;

            const segment = link.from.id === from.id ? link.renderNodes : [...link.renderNodes].reverse();
            points.push(...(points.length ? segment.slice(1) : segment));
        }

        return points;
    }

    /** Return the rendered attachment path for an externally supplied node ID. */
    function renderedAttachmentPath(nodeId) {
        const node = state.byId.get(nodeId) || state.byId.get(Number(nodeId));
        return node ? renderedPingPath(node) : [];
    }

    /** Resolve current SysView channel status even when its site node is collapsed. */
    function channelStatusForNodeId(nodeId) {
        const visible = state.byId.get(nodeId) || state.byId.get(Number(nodeId));
        if (visible?.raw?.channelStatus)
            return visible.raw.channelStatus;

        return state.channelStatusByNodeId.get(nodeId) || state.channelStatusByNodeId.get(Number(nodeId)) || null;
    }

    /** Index SysView status by physical and virtual topology node ID. */
    function rebuildChannelStatusIndex() {
        state.channelStatusByNodeId.clear();

        for (const tile of state.channelTiles.values()) {
            const controlId = Number(tile.peerId);
            const uniqueId = Number(tile.uniqueId);
            const channelPeerId = Number(tile.payload?.peerId);

            if (controlId === uniqueId)
                state.channelStatusByNodeId.set(controlId, tile.payload || {});

            if (channelPeerId)
                state.channelStatusByNodeId.set(channelPeerId, tile.payload || {});
            else
                state.channelStatusByNodeId.set(`vc:${controlId}:${uniqueId}`, tile.payload || {});
        }
    }

    /** Return the shortest tree path between two topology nodes. */
    function routeBetween(source, destination) {
        const sourcePath = ancestors(source);
        const destinationPath = ancestors(destination);
        const destinationIds = new Map(destinationPath.map((node, index) => [node.id, index]));
        const joinIndex = sourcePath.findIndex((node) => destinationIds.has(node.id));
        if (joinIndex < 0)
            return [source, destination];

        const destinationJoin = destinationIds.get(sourcePath[joinIndex].id);
        return sourcePath.slice(0, joinIndex + 1).concat(destinationPath.slice(0, destinationJoin).reverse());
    }

    /** Route active streams only for granted calls, retaining separate protocol legs. */
    function routingCalls() {
        if (state.routingGrants === null || state.routingGrants === undefined)
            return Array.from(state.calls.values());

        const streamsByAddress = new Map();
        for (const call of state.calls.values()) {
            if (call.source === "rest" || !(Number(call.peerId) > 0))
                continue;
            const address = `${Number(call.peerId)}:${Number(call.dstId ?? call.tgid)}`;
            if (!streamsByAddress.has(address))
                streamsByAddress.set(address, []);
            streamsByAddress.get(address).push(call);
        }

        const calls = [];
        for (const grant of state.routingGrants) {
            const address = `${Number(grant.peerId)}:${Number(grant.dstId ?? grant.tgid)}`;
            const streams = (streamsByAddress.get(address) || []).filter((call) =>
                callMatchesGrant(call, grant) &&
                (grant.srcId === undefined || Number(grant.srcId) === Number(call.srcId)) &&
                (grant.slot === undefined || Number(grant.slot) === Number(call.slot)) &&
                (!grant.mode || grant.mode === call.mode));
            if (streams.length)
                calls.push(...streams);
            else if (!state.recentCallEnds.has(address))
                calls.push(grant);
        }
        return calls;
    }

    /** Replace routing grants only when a snapshot contains a successful grant list. */
    function updateRoutingGrants(snapshot) {
        if (!Object.hasOwn(snapshot, "grants"))
            return;
        const section = snapshot.grants;
        const grants = Array.isArray(section) ? section : section?.grants;
        if (section?.available === false || !Array.isArray(grants))
            return;

        state.routingGrants = grants.filter((grant) => grant && typeof grant === "object")
            .map((grant) => ({...grant, source: "rest", group: true}));
        invalidateTrafficFlows();
    }

    /**
     * Build active-call routes from their source through the root to permitted
     * FNEs, affiliated peers, consoles, and active SysView voice channels.
     * Inclusion, exclusion, always, active, and affiliation rules are applied
     * before a destination is admitted.
     * @returns {Array<object>} Renderable call paths.
     */
    function callRoutes() {
        const routes = [];
        for (const call of routingCalls()) {
            if (!callMatchesGrant(call, state.selectedGrant))
                continue;

            const knownSource = state.byId.get(Number(call.peerId));
            // A peerless SysView stream is not an independently routable
            // call. REST grants supply the authoritative origin, including
            // remote peers missing from this topology. Do not fan out a second
            // inferred copy while a grant is absent or between snapshots.
            if (!knownSource && !(Number(call.peerId) > 0))
                continue;
            // Calls received from outside the visible topology still traverse
            // the local FNE. Keep the real origin on the call for reconciliation.
            const source = knownSource || state.nodes.find((node) => node.kind === "core");
            if (!source)
                continue;

            const tgid = Number(call.dstId ?? call.tgid);
            const slot = Number(call.slot ?? 0);
            const rule = state.talkgroupRules.get(`${tgid}:${slot}`) || state.talkgroupRules.get(`${tgid}:*`);
            if (rule && !rule.active)
                continue;

            const allowed = (node) => {
                if (!rule || node.kind === "core" || node.kind === "site")
                    return true;

                const id = Number(node.raw?.routePeerId ?? node.id);
                const inclusion = rule.inclusion || [];
                const exclusion = rule.exclusion || [];
                return inclusion.length ? inclusion.includes(id) : !exclusion.includes(id);
            };
            const sourceAncestors = ancestors(source);

            const root = sourceAncestors.find((node) => node.kind === "core") || state.nodes.find((node) => node.kind === "core");
            if (!root)
                continue;

            const sourceFne = sourceAncestors.find((node) => ["core", "neighbor"].includes(node.kind));
            const sourceToRoot = sourceAncestors.slice(0, sourceAncestors.findIndex((node) => node.id === root.id) + 1);
            const endpoints = new Map();
            const affiliatedPeers = new Set(state.affiliations.get(tgid) || []);

            // add allowed neighbor FNEs as destinations, excluding the source FNE
            for (const node of state.nodes)
                if (node.kind === "neighbor" && node.id !== sourceFne?.id && allowed(node)) endpoints.set(node.id, node);

            // add active virtual channels as destinations when their last destination matches the talkgroup
            for (const node of state.nodes) {
                if (!node.raw?.virtualChannel || !allowed(node))
                    continue;

                const status = node.raw.channelStatus || {};
                if (enabled(status.tx) && Number(status.lastDstId) === tgid)
                    endpoints.set(node.id, node);
            }

            // add allowed peers, consoles, controls, and channels when the rule permits them
            if (rule || !knownSource)
                for (const node of state.nodes) {
                    if (!["peer", "console", "control", "channel"].includes(node.kind) || node.id === source.id || !allowed(node))
                        continue;
                    if (node.raw?.virtualChannel)
                        continue;

                    const always = (rule?.always || []).includes(Number(node.id));
                    if (!rule?.affiliated || always || node.kind === "console" || affiliatedPeers.has(Number(node.id)))
                        endpoints.set(node.id, node);
                }

            // add affiliated peers as destinations when they are allowed and are not the source
            for (const id of affiliatedPeers) {
                const destination = state.byId.get(id);
                if (destination && destination.id !== source.id && allowed(destination))
                    endpoints.set(destination.id, destination);
            }

            // record the starting index so broadcast length is calculated only from this call's routes
            const callRouteStart = routes.length;
            if (!endpoints.size) routes.push({
                call,
                nodes: sourceToRoot
            });

            // route each allowed endpoint through the shared core, skipping paths that cross disallowed ancestors
            for (const endpoint of endpoints.values()) {
                const endpointAncestors = ancestors(endpoint);
                const rootIndex = endpointAncestors.findIndex((node) => node.id === root.id);
                if (rootIndex < 0)
                    continue;

                const rootToEndpoint = endpointAncestors.slice(0, rootIndex + 1).reverse();
                if (rootToEndpoint.slice(1).some((node) => !allowed(node)))
                    continue;

                routes.push({
                    call,
                    nodes: sourceToRoot.concat(rootToEndpoint.slice(1))
                });
            }

            const callRoutes = routes.slice(callRouteStart);
            const broadcastLength = Math.max(...callRoutes.map((route) => pathLength(route.nodes)), 1);

            // assign each route the longest path length for this call, with a minimum of one
            for (const route of callRoutes)
                route.broadcastLength = broadcastLength;
        }

        return routes;
    }

    /** Normalize call modes without inferring a protocol from channel state. */
    function trafficModeIndex(mode) {
        const normalized = String(mode ?? "").toUpperCase().replace(/[\s_-]+/g, "");
        const index = trafficModes.indexOf(normalized === "P25PHASE2" ? "P25P2" : normalized);
        return index < 0 ? trafficModes.length - 1 : index;
    }

    /**
     * Consolidate overlapping call paths while retaining their direction.
     * Source-to-root edges are originating TX; root-to-leaf edges are receiving
     * RX. Opposite directions on the same physical trunk remain separate.
     */
    function consolidatedCallEdges(routes) {
        const edges = new Map();

        // merge identical directed segments and tones across routes, collecting their calls and talkgroups
        for (const route of routes) {
            const identity = `${callKey(route.call)}:${Number(route.call.slot ?? 0)}`;
            const rootIndex = route.nodes.findIndex((node) => node.kind === "core");

            // find the core boundary to distinguish originating TX from receiving RX
            for (let index = 1; index < route.nodes.length; index += 1) {
                const from = route.nodes[index - 1];
                const to = route.nodes[index];
                const tone = rootIndex >= 0 && index > rootIndex ? "receive" : "origin";
                const trunk = [from, to].every((node) => ["core", "neighbor"].includes(node.kind));
                // A physical trunk carries at most one line for each traffic
                // direction even when several calls traverse it or a route
                // describes the same endpoints in the opposite order.
                const endpoints = trunk ? [String(from.id), String(to.id)].sort().join("<>") : `${from.id}>${to.id}`;
                const key = `${endpoints}:${tone}`;

                // reuse the consolidated edge for this directed segment and tone
                let edge = edges.get(key);
                if (!edge) {
                    edge = {
                        nodes: [from, to],
                        tone,
                        modes: new Set(),
                        calls: new Map(),
                        tgids: new Set(),
                        trunk
                    };
                    edges.set(key, edge);
                }
                edge.calls.set(identity, route.call);
                edge.modes.add(trafficModeIndex(route.call.mode));

                const tgid = Number(route.call.dstId ?? route.call.tgid);

                // track unique numeric destination talkgroups on this edge
                if (Number.isFinite(tgid) && tgid > 0)
                    edge.tgids.add(tgid);
            }
        }

        return Array.from(edges.values());
    }

    /** Discard derived route geometry after call, policy, or layout changes. */
    function invalidateTrafficFlows() {
        state.simplifiedTrafficPaths = null;
        state.activityRenderCache = null;
        requestRender();
        if (state.trafficFlows === null)
            return;

        state.trafficFlowsDirty = true;
        if (trafficFlowRenderTimer !== null)
            return;

        const rebuild = () => {
            trafficFlowRenderTimer = null;
            if (!state.trafficFlowsDirty)
                return;
            state.trafficFlows = buildTrafficFlows();
            state.trafficFlowsDirty = false;
            requestRender();
        };
        // Allow high-rate SysView changes to settle before requesting idle
        // work. This bounds route reconstruction to one coalesced pass instead
        // of rebuilding between consecutive websocket batches.
        trafficFlowRenderTimer = setTimeout(() => {
            if (typeof requestIdleCallback === "function")
                trafficFlowRenderTimer = requestIdleCallback(rebuild, {timeout: 250});
            else
                rebuild();
        }, 180);
    }

    /** Build the current traffic routes and their sampled render geometry. */
    function buildTrafficFlows() {
        const activeTrunks = new Set();
        const flows = consolidatedCallEdges(callRoutes()).map((flow) => {
            const renderNodes = curvedPathPoints(flow.nodes);
            const trunkKey = flow.trunk ? `${flow.nodes.map((node) => String(node.id)).sort().join("<>")}:${flow.tone}` : null;
            const renderedFlow = {
                ...flow,
                pulseModes: [...flow.modes].sort((a, b) => a - b),
                renderNodes,
                routeLength: pathLength(renderNodes),
                trunkKey
            };
            if (trunkKey) {
                activeTrunks.add(trunkKey);
                if (!trunkRevealStates.has(trunkKey))
                    trunkRevealStates.set(trunkKey, {distance: 0, lastAt: null, clearing: false, flow: renderedFlow});
                else {
                    const reveal = trunkRevealStates.get(trunkKey);
                    reveal.clearing = false;
                    reveal.flow = renderedFlow;
                }
            }
            return renderedFlow;
        });
        for (const [key, reveal] of trunkRevealStates) {
            if (activeTrunks.has(key))
                continue;
            if (!fancyAnimations() || reducedMotion) {
                trunkRevealStates.delete(key);
                continue;
            }
            if (!reveal.clearing) {
                reveal.clearing = true;
                reveal.lastAt = null;
            }
        }
        return flows;
    }

    /** Build traffic routes once, then keep drawing the last valid set while updates settle. */
    function renderableTrafficFlows() {
        if (state.trafficFlows === null) {
            state.trafficFlows = buildTrafficFlows();
            state.trafficFlowsDirty = false;
        }

        return state.trafficFlows;
    }

    /** Offset a sampled polyline while averaging adjacent normals at its joins. */
    function offsetPolyline(points, distance) {
        return points.map((point, index) => {
            const previous = points[Math.max(0, index - 1)];
            const next = points[Math.min(points.length - 1, index + 1)];
            const dx = next.x - previous.x;
            const dy = next.y - previous.y;
            const length = Math.hypot(dx, dy) || 1;
            return {
                x: point.x - dy / length * distance,
                y: point.y + dx / length * distance
            };
        });
    }

    /** Return the stable physical side assigned to a directional trunk flow. */
    function trafficTrackSide(flow) {
        const canonicalDirection = String(flow.nodes[0].id) < String(flow.nodes[flow.nodes.length - 1].id) ? 1 : -1;
        return canonicalDirection * (flow.tone === "receive" ? 1 : -1);
    }

    /** Return centered local geometry or one side of an active FNE trunk. */
    function trafficTrackNodes(flow, zoom) {
        const nodes = flow.renderNodes || flow.nodes;
        if (!flow.trunk || nodes.length < 2)
            return nodes;

        // Normalize against physical endpoint order because TX and RX routes
        // traverse the same trunk in opposite point order.
        return offsetPolyline(nodes, trafficTrackSide(flow) * 5.5 / zoom);
    }

    /** Cache active call tracks by direction for large-topology rendering. */
    function simplifiedTrafficPaths(flows) {
        if (state.simplifiedTrafficPaths?.flows === flows && (state.zooming || state.simplifiedTrafficPaths.zoom === state.camera.zoom))
            return state.simplifiedTrafficPaths;

        const zoom = state.camera.zoom;
        const paths = {
            origin: new Path2D(),
            receive: new Path2D()
        };
        const trackNodes = new Map();
        for (const flow of flows) {
            const nodes = trafficTrackNodes(flow, zoom);
            if (nodes.length < 2)
                continue;
            trackNodes.set(flow, nodes);
            if (flow.trunk)
                continue;
            const tone = flow.tone === "receive" ? "receive" : "origin";
            const path = paths[tone];
            path.moveTo(nodes[0].x, nodes[0].y);
            for (let index = 1; index < nodes.length; index += 1)
                path.lineTo(nodes[index].x, nodes[index].y);
        }

        state.simplifiedTrafficPaths = {flows, paths, trackNodes, zoom};
        return state.simplifiedTrafficPaths;
    }

    /** Cache static orbit and link geometry into a few batched canvas paths. */
    function rebuildBackgroundPaths() {
        if (typeof Path2D !== "function") {
            state.backgroundPaths = null;
            return;
        }

        const orbitPaths = new Map();
        for (const orbit of state.orbits) {
            const fneOrbit = orbit.kind === "fne";
            const key = fneOrbit ? "fne" : "peer";
            let entry = orbitPaths.get(key);
            if (!entry) {
                entry = {
                    path: new Path2D(),
                    color: fneOrbit ? colors.fneOrbit : colors.orbit,
                    alpha: fneOrbit ? .72 : .82,
                    width: fneOrbit ? 1.45 : 1.05
                };
                orbitPaths.set(key, entry);
            }

            if (orbit.kind === "spiral") {
                for (let angle = 0; angle <= orbit.maxAngle + .04; angle += .08) {
                    const radius = orbit.startRadius + orbit.radialStep * angle;
                    const renderedAngle = angle + (orbit.startAngle ?? -Math.PI / 2);
                    const x = orbit.x + Math.cos(renderedAngle) * radius;
                    const y = orbit.y + Math.sin(renderedAngle) * radius;
                    if (!angle) entry.path.moveTo(x, y);
                    else entry.path.lineTo(x, y);
                }
            } else {
                entry.path.moveTo(orbit.x + orbit.radius, orbit.y);
                entry.path.arc(orbit.x, orbit.y, orbit.radius, 0, Math.PI * 2);
            }
        }

        const linkPaths = new Map();
        for (const link of state.links) {
            const color = connectionColor(link);
            const fneLink = link.kind === "fne";
            const key = `${color}:${fneLink ? "fne" : "peer"}`;
            let entry = linkPaths.get(key);
            if (!entry) {
                entry = {
                    path: new Path2D(),
                    color,
                    alpha: fneLink ? .9 : .78,
                    width: fneLink ? 1.8 : 1.15
                };
                linkPaths.set(key, entry);
            }
            const points = link.renderNodes || [link.from, link.to];
            if (points.length < 2) continue;
            entry.path.moveTo(points[0].x, points[0].y);
            for (let index = 1; index < points.length; index += 1)
                entry.path.lineTo(points[index].x, points[index].y);
        }

        state.backgroundPaths = {
            orbits: Array.from(orbitPaths.values()),
            links: Array.from(linkPaths.values())
        };
    }

    // ---------------------------------------------------------------------
    // Canvas geometry and rendering
    // ---------------------------------------------------------------------

    /** Sample quadratic curves between nodes into drawable polyline points. */
    function curvedPathPoints(nodes) {
        if (nodes.length < 2)
            return nodes;

        const points = [nodes[0]];

        // build a quadratic Bézier curve for each segment, bending consistently based on node IDs
        for (let index = 1; index < nodes.length; index += 1) {
            const from = nodes[index - 1];
            const to = nodes[index];
            const first = String(from.id) <= String(to.id) ? from : to;
            const second = first === from ? to : from;
            const dx = second.x - first.x;
            const dy = second.y - first.y;
            const length = Math.hypot(dx, dy) || 1;
            const bend = Math.min(55, Math.max(12, length * .15));
            const control = {
                x: (from.x + to.x) / 2 - dy / length * bend,
                y: (from.y + to.y) / 2 + dx / length * bend
            };
            const steps = Math.max(8, Math.min(20, Math.ceil(length / 45)));

            // sample the quadratic Bézier curve between the endpoints
            for (let step = 1; step <= steps; step += 1) {
                const t = step / steps;
                const inverse = 1 - t;
                points.push({
                    x: inverse * inverse * from.x + 2 * inverse * t * control.x + t * t * to.x,
                    y: inverse * inverse * from.y + 2 * inverse * t * control.y + t * t * to.y
                });
            }
        }

        return points;
    }

    /** Draw a straight or curved world-space polyline. */
    function drawPolyline(nodes, color, width, alpha, curve = true) {
        const points = curve ? curvedPathPoints(nodes) : nodes;
        if (points.length < 2) return;
        ctx.globalAlpha = alpha;
        ctx.strokeStyle = color;
        ctx.lineWidth = width;
        ctx.beginPath();
        ctx.moveTo(points[0].x, points[0].y);

        // connect each sampled point to draw the polyline
        for (const point of points.slice(1))
            ctx.lineTo(point.x, point.y);

        ctx.stroke();
        ctx.globalAlpha = 1;
    }

    /** Select a connection color based on its destination node type. */
    function connectionColor(link) {
        // FNE trunks use the same idle green as ordinary connections. Active
        // calls add their separate orange TX and blue RX traffic tracks.
        if (link.kind === "fne")
            return colors.peer;
        return colors[link.to.kind] || colors.link;
    }

    /** Cache cumulative segment lengths for repeated particle lookups. */
    function pathMetrics(nodes) {
        const cached = pathMetricsCache.get(nodes);
        if (cached)
            return cached;

        const cumulative = new Float64Array(nodes.length);
        for (let index = 1; index < nodes.length; index += 1)
            cumulative[index] = cumulative[index - 1] + Math.hypot(nodes[index].x - nodes[index - 1].x, nodes[index].y - nodes[index - 1].y);
        const metrics = {cumulative, length: cumulative[cumulative.length - 1] || 0};
        pathMetricsCache.set(nodes, metrics);
        return metrics;
    }

    /** Return the total Euclidean length of a sampled path. */
    function pathLength(nodes) {
        return pathMetrics(nodes).length;
    }

    /** Trace a path prefix ending at an absolute distance. */
    function tracePathPrefix(context, nodes, distance) {
        const {cumulative, length} = pathMetrics(nodes);
        const end = Math.max(0, Math.min(length, distance));
        context.beginPath();
        context.moveTo(nodes[0].x, nodes[0].y);
        for (let index = 1; index < nodes.length && cumulative[index] <= end; index += 1)
            context.lineTo(nodes[index].x, nodes[index].y);
        if (end < length) {
            const point = pointAtDistance(nodes, end);
            context.lineTo(point.x, point.y);
        }
    }

    /** Advance and return one active trunk's Fancy reveal distance. */
    function trunkRevealDistance(flow, nodes, timestamp) {
        const length = pathLength(nodes);
        if (!flow.trunkKey)
            return length;

        const reveal = trunkRevealStates.get(flow.trunkKey);
        if (!reveal)
            return length;
        if (!fancyAnimations() || reducedMotion) {
            reveal.distance = length;
            reveal.lastAt = timestamp;
            return length;
        }
        const elapsed = reveal.lastAt === null ? 0 : Math.max(0, timestamp - reveal.lastAt) / 1000;
        reveal.lastAt = timestamp;
        reveal.distance = Math.min(length, reveal.distance + elapsed * trunkRevealSpeed / state.camera.zoom);
        return reveal.distance;
    }

    /** Retract and return one cleared trunk's remaining Fancy track distance. */
    function trunkRetractionDistance(reveal, nodes, timestamp) {
        if (!fancyAnimations() || reducedMotion)
            return 0;
        const elapsed = reveal.lastAt === null ? 0 : Math.max(0, timestamp - reveal.lastAt) / 1000;
        reveal.lastAt = timestamp;
        reveal.distance = Math.max(0, Math.min(pathLength(nodes), reveal.distance) - elapsed * trunkRevealSpeed / state.camera.zoom);
        return reveal.distance;
    }

    /** Locate a point at an absolute distance along a sampled path. */
    function pointAtDistance(nodes, distance) {
        if (nodes.length < 2)
            return nodes[0];

        const {cumulative, length} = pathMetrics(nodes);
        const target = Math.max(0, Math.min(length, distance));
        let low = 1;
        let high = cumulative.length - 1;
        while (low < high) {
            const middle = (low + high) >>> 1;
            if (cumulative[middle] < target)
                low = middle + 1;
            else
                high = middle;
        }

        const from = nodes[low - 1];
        const to = nodes[low];
        const segmentLength = cumulative[low] - cumulative[low - 1];
        const ratio = segmentLength ? (target - cumulative[low - 1]) / segmentLength : 0;
        return {
            x: from.x + (to.x - from.x) * ratio,
            y: from.y + (to.y - from.y) * ratio
        };
    }

    /** Draw an oriented elliptical call particle along a sampled path. */
    function drawTrafficParticle(nodes, distance, head, routeLength) {
        const point = pointAtDistance(nodes, distance);
        const before = pointAtDistance(nodes, Math.max(0, distance - 2));
        const after = pointAtDistance(nodes, Math.min(routeLength, distance + 2));
        const angle = Math.atan2(after.y - before.y, after.x - before.x);
        const radiusX = (head ? 5.6 : 2.9) / state.camera.zoom;
        const radiusY = (head ? 4.1 : 2.1) / state.camera.zoom;
        ctx.save();
        ctx.translate(point.x, point.y);
        ctx.rotate(angle);
        ctx.beginPath();
        ctx.ellipse(0, 0, radiusX, radiusY, 0, 0, Math.PI * 2);
        ctx.fill();
        ctx.restore();
    }

    /** Return a cached fixed-pixel ellipse and chevron sprite for one mode color. */
    function trafficPulseSprite(color) {
        if (trafficPulseSprites.has(color))
            return trafficPulseSprites.get(color);

        const sprite = document.createElement("canvas");
        const spriteCtx = sprite.getContext("2d");
        const ratio = 2;
        const width = 52;
        const height = 34;
        sprite.width = width * ratio;
        sprite.height = height * ratio;
        spriteCtx.scale(ratio, ratio);
        spriteCtx.translate(17, height / 2);
        spriteCtx.fillStyle = color;
        spriteCtx.globalAlpha = .3;
        spriteCtx.shadowColor = color;
        spriteCtx.shadowBlur = 10;
        spriteCtx.beginPath();
        spriteCtx.ellipse(0, 0, 6.7, 5, 0, 0, Math.PI * 2);
        spriteCtx.fill();
        spriteCtx.globalAlpha = 1;
        spriteCtx.shadowBlur = 4;
        spriteCtx.beginPath();
        spriteCtx.ellipse(0, 0, 5.6, 4.1, 0, 0, Math.PI * 2);
        spriteCtx.fill();
        spriteCtx.shadowBlur = 5;
        spriteCtx.strokeStyle = color;
        spriteCtx.lineWidth = 2;
        spriteCtx.lineCap = "round";
        spriteCtx.lineJoin = "round";
        spriteCtx.beginPath();
        spriteCtx.moveTo(11.5, -3.5);
        spriteCtx.lineTo(17.5, 0);
        spriteCtx.lineTo(11.5, 3.5);
        spriteCtx.stroke();

        const entry = {sprite, width, height, centerX: 17, centerY: height / 2};
        trafficPulseSprites.set(color, entry);
        return entry;
    }

    /** Draw one cached pulse sprite aligned with its route tangent. */
    function drawTrafficPulseSprite(nodes, distance, color, routeLength) {
        const point = pointAtDistance(nodes, distance);
        const sample = 3 / state.camera.zoom;
        const before = pointAtDistance(nodes, Math.max(0, distance - sample));
        const after = pointAtDistance(nodes, Math.min(routeLength, distance + sample));
        const angle = Math.atan2(after.y - before.y, after.x - before.x);
        const entry = trafficPulseSprite(color);
        const scale = 1 / state.camera.zoom;
        ctx.save();
        ctx.translate(point.x, point.y);
        ctx.rotate(angle);
        ctx.scale(scale, scale);
        ctx.drawImage(entry.sprite, -entry.centerX, -entry.centerY, entry.width, entry.height);
        ctx.restore();
    }

    /** Draw a curve-aligned chevron at the leading edge of a call burst. */
    function drawTrafficChevron(nodes, distance, color, routeLength) {
        const clampedDistance = Math.max(0, Math.min(routeLength, distance));
        const tangentSample = 3 / state.camera.zoom;
        const point = pointAtDistance(nodes, clampedDistance);
        const before = pointAtDistance(nodes, Math.max(0, clampedDistance - tangentSample));
        const after = pointAtDistance(nodes, Math.min(routeLength, clampedDistance + tangentSample));
        const angle = Math.atan2(after.y - before.y, after.x - before.x);
        const scale = 1 / state.camera.zoom;
        ctx.save();
        ctx.translate(point.x, point.y);
        ctx.rotate(angle);
        ctx.strokeStyle = color;
        ctx.lineWidth = 2 * scale;
        ctx.lineCap = "round";
        ctx.lineJoin = "round";
        ctx.shadowColor = color;
        ctx.shadowBlur = 10.8 * scale;
        ctx.beginPath();
        ctx.moveTo(-3.5 * scale, -3.5 * scale);
        ctx.lineTo(2.8 * scale, 0);
        ctx.lineTo(-3.5 * scale, 3.5 * scale);
        ctx.stroke();
        ctx.restore();
    }

    /** Locate a point at normalized progress from zero through one. */
    function pointAlong(nodes, progress) {
        const segments = [];
        let total = 0;

        // build a list of segments and their lengths so progress can be mapped to distance
        for (let index = 1; index < nodes.length; index += 1) {
            const length = Math.hypot(nodes[index].x - nodes[index - 1].x, nodes[index].y - nodes[index - 1].y);
            segments.push({
                from: nodes[index - 1],
                to: nodes[index],
                length
            });
            total += length;
        }

        let target = progress * total;

        // Walk the segments until the remaining distance falls within one segment.
        for (const segment of segments) {
            // interpolate within the segment when the target distance falls inside it
            if (target <= segment.length) {
                const ratio = segment.length ? target / segment.length : 0;
                return {
                    x: segment.from.x + (segment.to.x - segment.from.x) * ratio,
                    y: segment.from.y + (segment.to.y - segment.from.y) * ratio
                };
            }
            target -= segment.length;
        }

        return nodes[nodes.length - 1];
    }

    /** Build constant-time call origin and destination lookups for one render pass. */
    function activeCallIndexes(flows = []) {
        const peers = new Set();
        const destinations = new Set();
        for (const call of routingCalls()) {
            const peerId = Number(call.peerId);
            const destination = Number(call.dstId ?? call.tgid);
            if (Number.isFinite(peerId) && peerId > 0)
                peers.add(peerId);
            if (Number.isFinite(destination) && destination > 0)
                destinations.add(destination);
        }
        const receivingNodes = new Set(flows.filter((flow) => flow.tone === "receive").map((flow) => flow.nodes.at(-1)?.id).filter((id) => id !== undefined));
        return {peers, destinations, receivingNodes};
    }

    /** Return whether a physical peer currently originates an active call. */
    function isOnAir(id, indexes = activeCallIndexes()) {
        const peerId = Number(id);
        return Number.isFinite(peerId) && peerId > 0 && indexes.peers.has(peerId);
    }

    /** Resolve a channel's originating or receiving activity from SysView. */
    function channelActivity(node, indexes = activeCallIndexes()) {
        if (!["control", "channel"].includes(node.kind))
            return null;

        const status = node.raw?.channelStatus || {};
        if (node.kind === "control" && !enhancedVoice(status) && !enhancedVoice(node.raw?.config))
            return null;

        const nodeId = Number(node.id);
        const routePeerId = Number(node.raw?.routePeerId ?? node.id);
        const transmittingToChannel = enabled(status.tx);
        const sourceId = Number(status.lastSrcId);
        const destination = Number(status.lastDstId);
        const activeDestination = destination > 0 && indexes.destinations.has(destination);

        // A physical VC with its own peer ID is an unambiguous call origin.
        if (Number.isFinite(nodeId) && nodeId > 0 && indexes.peers.has(nodeId))
            return "origin";

        // Virtual VCs share a controlling peer, so require real channel IDs
        // before associating one with the originating call. Zero/empty status
        // values represent an idle VC and must retain its normal green color.
        const virtualOrigin = node.raw?.virtualChannel && routePeerId > 0 && sourceId > 0 && destination > 0 && routingCalls().some((call) => Number(call.peerId) === routePeerId && Number(call.dstId ?? call.tgid) === destination && Number(call.srcId) === sourceId);
        if (virtualOrigin)
            return "origin";

        // SysView's tx flag means the FNE is transmitting toward this channel,
        // so it is a receiving/RX endpoint in the topology. Resolve that state
        // before matching shared call identifiers used by virtual site VCs.
        if (transmittingToChannel && activeDestination)
            return "receive";

        return null;
    }

    /** Resolve explicit TX/RX presentation without coloring structural sites. */
    function nodeActivity(node, indexes) {
        if (node.kind === "site")
            return null;
        if (["control", "channel"].includes(node.kind))
            return channelActivity(node, indexes);
        if (!["peer", "console"].includes(node.kind))
            return null;
        if (isOnAir(node.id, indexes))
            return "origin";
        return indexes.receivingNodes.has(node.id) ? "receive" : null;
    }

    /** Preserve an active peer's type with an outer ring while its body shows TX/RX. */
    function activityTypeRingColor(node, activity) {
        if (!activity)
            return null;
        if (node.kind === "console")
            return colors.console;
        if (["peer", "channel"].includes(node.kind))
            return colors.peer;
        if (node.kind === "control" && (enhancedVoice(node.raw?.channelStatus) || enhancedVoice(node.raw?.config)))
            return colors.peer;
        return null;
    }

    /** Cache node and site activity until call routes or channel state change. */
    function renderActivityState(flows) {
        if (state.activityRenderCache?.flows === flows)
            return state.activityRenderCache;

        const indexes = activeCallIndexes(flows);
        const nodes = new Map();
        const sites = new Map();
        for (const node of state.nodes) {
            const activity = nodeActivity(node, indexes);
            nodes.set(node.id, activity);
            if (!activity)
                continue;
            const parent = state.byId.get(node.parent) || state.byId.get(Number(node.parent));
            if (parent?.kind === "site" && (activity === "origin" || !sites.has(parent.id)))
                sites.set(parent.id, activity);
        }
        state.activityRenderCache = {flows, indexes, nodes, sites};
        return state.activityRenderCache;
    }

    /** Draw and expire short-lived non-call pulse animations. */
    function drawTransientPulses(timestamp, simplified = false) {
        // Keep future pulses outside the hot render list. Snapshot counters
        // advance together, but only a few staggered pulses are active at once.
        if (state.pendingPulses.length) {
            const waiting = [];
            for (const pulse of state.pendingPulses) {
                const readyAt = pulse.follows ? pulse.follows.completedAt === null ? Infinity : pulse.follows.completedAt + pulse.followDelay : pulse.startedAt;
                if (readyAt <= timestamp) {
                    pulse.lastAt = timestamp;
                    state.pulses.push(pulse);
                } else
                    waiting.push(pulse);
            }
            state.pendingPulses = waiting;
        }
        for (const pulse of state.pulses) {
            const elapsed = Math.max(0, timestamp - pulse.lastAt) / 1000;
            pulse.lastAt = timestamp;
            pulse.distance = Math.min(pulse.length, pulse.distance + elapsed * pulse.speed / state.camera.zoom);
            if (pulse.distance >= pulse.length && pulse.completedAt === null)
                pulse.completedAt = timestamp;
        }
        state.pulses = state.pulses.filter((pulse) => pulse.completedAt === null);

        if (simplified) {
            const pointsByColor = new Map();
            for (const pulse of state.pulses) {
                const point = pointAtDistance(pulse.nodes, pulse.distance);
                if (!pointsByColor.has(pulse.color))
                    pointsByColor.set(pulse.color, []);
                pointsByColor.get(pulse.color).push(point);
            }
            ctx.globalAlpha = 1;
            const radius = 3.2 / state.camera.zoom;
            for (const [color, points] of pointsByColor) {
                ctx.fillStyle = color;
                ctx.shadowColor = color;
                ctx.shadowBlur = 7 / state.camera.zoom;
                ctx.beginPath();
                for (const point of points) {
                    ctx.moveTo(point.x + radius, point.y);
                    ctx.arc(point.x, point.y, radius, 0, Math.PI * 2);
                }
                ctx.fill();
            }
            ctx.shadowBlur = 0;
            return;
        }

        // Draw the active pulses after completed legs have been removed.
        for (const pulse of state.pulses) {
            const tailSpacing = 5 / state.camera.zoom;

            // draw the pulse head and progressively fainter tail dots behind it
            for (let tail = 0; tail < 7; tail += 1) {
                const point = pointAtDistance(pulse.nodes, Math.max(0, pulse.distance - tail * tailSpacing));
                ctx.globalAlpha = 1 - tail / 7;
                ctx.fillStyle = pulse.color;
                ctx.shadowColor = pulse.color;
                ctx.shadowBlur = tail === 0 ? 8 / state.camera.zoom : 0;
                ctx.beginPath();
                ctx.arc(point.x, point.y, (tail === 0 ? 3.6 : 2.2) / state.camera.zoom, 0, Math.PI * 2);
                ctx.fill();
            }
        }

        ctx.globalAlpha = 1;
        ctx.shadowBlur = 0;
    }

    /** Test two world-space label boxes for overlap. */
    function boxesOverlap(first, second, padding = 0) {
        return first.left < second.right + padding && first.right > second.left - padding && first.top < second.bottom + padding && first.bottom > second.top - padding;
    }

    /**
     * Find a readable trunk-label position that avoids nodes and prior labels.
     * @returns {{x: number, y: number}|null} Selected world position.
     */
    function trunkLabelPosition(nodes, width, height, reserved, side) {
        const candidates = [
            .5,
            .42,
            .58,
            .34,
            .66,
            .26,
            .74
        ];

        // Keep the label outside its related track while trying progressively
        // different positions along the same side of the trunk.
        for (const progress of candidates) {
            const point = pointAlong(nodes, progress);
            const before = pointAlong(nodes, Math.max(0, progress - .015));
            const after = pointAlong(nodes, Math.min(1, progress + .015));
            const length = Math.hypot(after.x - before.x, after.y - before.y) || 1;
            const offset = 15 / state.camera.zoom;
            const x = point.x - (after.y - before.y) / length * offset * side;
            const y = point.y + (after.x - before.x) / length * offset * side;
            const box = {
                left: x - width / 2,
                right: x + width / 2,
                top: y - height / 2,
                bottom: y + height / 2
            };
            const hitsLabel = reserved.some((other) => boxesOverlap(box, other, 5 / state.camera.zoom));
            const hitsNode = state.nodes.some((node) => {
                const horizontalClearance = Math.max(node.r + 18, String(node.name || "").length * 3.2) / state.camera.zoom;
                const upperClearance = (node.r + 18) / state.camera.zoom;
                const lowerClearance = (node.r + 42) / state.camera.zoom;
                return x >= node.x - horizontalClearance - width / 2 && x <= node.x + horizontalClearance + width / 2 && y >= node.y - upperClearance - height / 2 && y <= node.y + lowerClearance + height / 2;
            });

            // accept the first candidate that avoids both reserved labels and node clearances
            if (!hitsLabel && !hitsNode) {
                reserved.push(box);
                return {
                    x,
                    y
                };
            }
        }

        return null;
    }

    /** Compute collision-free trunk labels once per flow set and zoom level. */
    function layoutTrafficLabels(flows) {
        const zoom = state.camera.zoom;
        if (flows.every((flow) => !flow.trunk || !flow.tgids?.size || flow.labelLayout?.zoom === zoom))
            return;

        const reserved = [];
        ctx.save();
        ctx.font = "700 10px ui-monospace, monospace";
        for (const flow of flows) {
            if (!flow.trunk || !flow.tgids?.size)
                continue;
            const text = `${flow.calls?.size || 1} CALLS - ${flow.tgids.size} TGS`;
            const pixelWidth = Math.ceil(ctx.measureText(text).width) + 14;
            const pixelHeight = 20;
            flow.labelLayout = {
                zoom,
                text,
                pixelWidth,
                pixelHeight,
                position: trunkLabelPosition(trafficTrackNodes(flow, zoom), pixelWidth / zoom, pixelHeight / zoom, reserved, trafficTrackSide(flow))
            };
        }
        ctx.restore();
    }

    /** Draw one ordered layer of a consolidated traffic edge. */
    function drawTrafficFlow(flow, reservedLabels, phase) {
        const centeredNodes = flow.renderNodes || curvedPathPoints(flow.nodes);
        const nodes = phase === "label" ? centeredNodes : trafficTrackNodes({...flow, renderNodes: centeredNodes}, state.camera.zoom);
        if (nodes.length < 2)
            return;

        const callCount = flow.calls?.size || 1;
        const flowColor = flow.tone === "receive" ? colors.receive : colors.origin;
        const trackColor = flow.tone === "receive" ? colors.receiveTrack : colors.originTrack;

        // draw the route track before the animated traffic pulses
        if (phase === "track") {
            const trunkWidth = flow.trunk ? 2 : 0;
            drawPolyline(nodes, trackColor, (5.5 + trunkWidth + Math.min(3, Math.log2(callCount + 1))) / state.camera.zoom, .24, false);
            ctx.save();
            ctx.strokeStyle = trackColor;
            ctx.lineWidth = (flow.trunk ? 3 : 2.4) / state.camera.zoom;
            ctx.lineCap = "round";
            ctx.shadowColor = trackColor;
            ctx.shadowBlur = fancyAnimations() ? 3 / state.camera.zoom : 0;
            ctx.setLineDash([18 / state.camera.zoom, 12 / state.camera.zoom]);
            ctx.lineDashOffset = !reducedMotion ? -Math.round(state.dashDistance) / state.camera.zoom : 0;
            ctx.beginPath();
            ctx.moveTo(nodes[0].x, nodes[0].y);

            // trace the route through each remaining node before stroking it
            for (const node of nodes.slice(1))
                ctx.lineTo(node.x, node.y);

            ctx.stroke();
            ctx.restore();
        }

        // draw animated traffic pulses along the route
        if (phase === "pulses" && fancyAnimations() && !reducedMotion) {
            const routeLength = flow.trunk ? pathLength(nodes) : flow.routeLength || pathLength(nodes);
            const pulseModes = flow.pulseModes;
            // Fixed mode slots keep existing pulses stable as other modes join
            // or leave. Call and talkgroup counts do not change pulse density.
            const cycleLength = routeLength + trafficModes.length * trafficBurstSpacing + 96;
            const burstDistance = state.trafficDistance % cycleLength;
            for (const mode of pulseModes) {
                const pulseColor = trafficModeColors[mode];
                const delay = mode * trafficBurstSpacing;
                const distance = burstDistance - delay;

                // skip bursts that have not entered the route yet or have already passed its end
                if (distance < 0 || distance > routeLength)
                    continue;

                // draw the pulse tail from the head backward along the route
                for (let tail = 7; tail >= 0; tail -= 1) {
                    const particleDistance = Math.max(0, distance - tail * 7.5);
                    const alpha = 1 - tail / 8;
                    ctx.globalAlpha = alpha;
                    ctx.fillStyle = pulseColor;
                    ctx.shadowColor = pulseColor;
                    ctx.shadowBlur = tail === 0 ? 20 / state.camera.zoom : 0;
                    drawTrafficParticle(nodes, particleDistance, tail === 0, routeLength);
                }

                drawTrafficChevron(nodes, distance + 15 / state.camera.zoom, pulseColor, routeLength);
            }
            ctx.globalAlpha = 1;
            ctx.shadowBlur = 0;
        }

        // draw trunk call and talkgroup counts
        if (phase === "label" && flow.trunk && flow.tgids?.size) {
            if (fancyAnimations() && flow.trunkRevealComplete === false)
                return;
            const layout = flow.labelLayout;
            if (!layout)
                return;
            const {text, pixelWidth, pixelHeight} = layout;
            const label = layout.position;
            ctx.save();
            ctx.setLineDash([]);
            ctx.font = "700 10px ui-monospace, monospace";

            // place the label along the route while avoiding reserved label positions
            if (label) {
                ctx.translate(label.x, label.y);
                ctx.scale(1 / state.camera.zoom, 1 / state.camera.zoom);
                const left = -pixelWidth / 2;
                const top = -pixelHeight / 2;
                const radius = 5;
                ctx.beginPath();
                ctx.moveTo(left + radius, top);
                ctx.lineTo(left + pixelWidth - radius, top);
                ctx.quadraticCurveTo(left + pixelWidth, top, left + pixelWidth, top + radius);
                ctx.lineTo(left + pixelWidth, top + pixelHeight - radius);
                ctx.quadraticCurveTo(left + pixelWidth, top + pixelHeight, left + pixelWidth - radius, top + pixelHeight);
                ctx.lineTo(left + radius, top + pixelHeight);
                ctx.quadraticCurveTo(left, top + pixelHeight, left, top + pixelHeight - radius);
                ctx.lineTo(left, top + radius);
                ctx.quadraticCurveTo(left, top, left + radius, top);
                ctx.closePath();
                ctx.fillStyle = "rgba(17, 17, 17, .92)";
                ctx.fill();
                ctx.strokeStyle = flowColor;
                ctx.lineWidth = 1;
                ctx.stroke();
                ctx.fillStyle = flowColor;
                ctx.textAlign = "center";
                ctx.textBaseline = "middle";
                ctx.fillText(text, 0, .5);
            }
            ctx.restore();
        }
    }

    /** Stroke the visible prefix of one offset FNE trunk traffic track. */
    function strokeTrunkTrack(flow, nodes, distance) {
        const color = flow.tone === "receive" ? colors.receive : colors.origin;
        const track = flow.tone === "receive" ? colors.receiveTrack : colors.originTrack;
        ctx.globalAlpha = .24;
        ctx.strokeStyle = track;
        ctx.lineWidth = 8.5 / state.camera.zoom;
        tracePathPrefix(ctx, nodes, distance);
        ctx.stroke();
        ctx.globalAlpha = .8;
        ctx.strokeStyle = color;
        ctx.lineWidth = 2.6 / state.camera.zoom;
        ctx.setLineDash([18 / state.camera.zoom, 12 / state.camera.zoom]);
        ctx.lineDashOffset = !reducedMotion ? -Math.round(state.dashDistance) / state.camera.zoom : 0;
        tracePathPrefix(ctx, nodes, distance);
        ctx.stroke();
        ctx.setLineDash([]);
    }

    /** Draw large-topology call traffic with a bounded number of canvas operations. */
    function drawSimplifiedTraffic(flows, timestamp) {
        const {paths, trackNodes} = simplifiedTrafficPaths(flows);
        ctx.save();
        ctx.lineCap = "round";
        ctx.lineJoin = "round";
        for (const tone of ["origin", "receive"]) {
            const color = tone === "receive" ? colors.receive : colors.origin;
            const track = tone === "receive" ? colors.receiveTrack : colors.originTrack;
            ctx.globalAlpha = .24;
            ctx.strokeStyle = track;
            ctx.lineWidth = 6.5 / state.camera.zoom;
            ctx.stroke(paths[tone]);
            ctx.globalAlpha = .8;
            ctx.strokeStyle = color;
            ctx.lineWidth = 1.8 / state.camera.zoom;
            ctx.setLineDash([18 / state.camera.zoom, 12 / state.camera.zoom]);
            ctx.lineDashOffset = !reducedMotion ? -Math.round(state.dashDistance) / state.camera.zoom : 0;
            ctx.stroke(paths[tone]);
        }
        ctx.setLineDash([]);

        const trunkRevealDistances = new Map();
        for (const flow of flows) {
            if (!flow.trunk)
                continue;
            const nodes = trackNodes.get(flow) || flow.renderNodes || flow.nodes;
            const routeLength = pathLength(nodes);
            const revealDistance = trunkRevealDistance(flow, nodes, timestamp);
            trunkRevealDistances.set(flow, revealDistance);
            flow.trunkRevealComplete = revealDistance >= routeLength;
            strokeTrunkTrack(flow, nodes, revealDistance);
        }

        // Cleared tracks retain their last geometry while retracting from the
        // destination back toward the originating FNE.
        for (const [key, reveal] of [...trunkRevealStates]) {
            if (!reveal.clearing)
                continue;
            if (!fancyAnimations() || reducedMotion) {
                trunkRevealStates.delete(key);
                continue;
            }
            const nodes = trafficTrackNodes(reveal.flow, state.camera.zoom);
            const remaining = trunkRetractionDistance(reveal, nodes, timestamp);
            if (remaining <= 0) {
                trunkRevealStates.delete(key);
                continue;
            }
            strokeTrunkTrack(reveal.flow, nodes, remaining);
        }

        if (fancyAnimations() && !reducedMotion) {
            let visiblePulses = 0;
            for (const flow of flows) {
                const nodes = trackNodes.get(flow) || flow.renderNodes || flow.nodes;
                const routeLength = flow.trunk ? pathLength(nodes) : flow.routeLength || pathLength(nodes);
                const cycleLength = routeLength + trafficModes.length * trafficBurstSpacing + 96;

                const burstDistance = state.trafficDistance % cycleLength;
                for (const mode of flow.pulseModes) {
                    if (visiblePulses >= maxVisibleTrafficPulses)
                        break;
                    const distance = burstDistance - mode * trafficBurstSpacing;
                    if (distance < 0 || distance > routeLength)
                        continue;
                    if (flow.trunk && distance + 20 / state.camera.zoom > (trunkRevealDistances.get(flow) || 0))
                        continue;
                    drawTrafficPulseSprite(nodes, distance, trafficModeColors[mode], routeLength);
                    visiblePulses += 1;
                }
            }
        }
        ctx.restore();
    }

    /** Append a node's semantic shape to a canvas path. */
    function appendNodePath(path, node, radius) {
        // use distinct shapes to distinguish node types
        if (node.kind === "site") {
            path.rect(node.x - radius, node.y - radius, radius * 2, radius * 2);
            return;
        }

        // render control channels as diamonds
        if (node.kind === "control") {
            path.moveTo(node.x, node.y - radius);
            path.lineTo(node.x + radius, node.y);
            path.lineTo(node.x, node.y + radius);
            path.lineTo(node.x - radius, node.y);
            path.closePath();
            return;
        }

        // render core and neighbor nodes as hexagons
        if (["core", "neighbor"].includes(node.kind)) {
            for (let point = 0; point < 6; point += 1) {
                const angle = Math.PI / 6 + point * Math.PI / 3;
                const x = node.x + Math.cos(angle) * radius;
                const y = node.y + Math.sin(angle) * radius;
                if (!point) path.moveTo(x, y);
                else path.lineTo(x, y);
            }
            path.closePath();
            return;
        }

        path.moveTo(node.x + radius, node.y);
        path.arc(node.x, node.y, radius, 0, Math.PI * 2);
    }

    /** Construct the current canvas path for one highlighted node. */
    function nodePath(node, radius) {
        ctx.beginPath();
        appendNodePath(ctx, node, radius);
    }

    /** Cache inactive node shapes by color to minimize native canvas operations. */
    function cachedNodeRenderPaths() {
        if (typeof Path2D !== "function")
            return null;

        const zoom = state.camera.zoom;
        if (state.nodeRenderPaths?.zoom === zoom && state.nodeRenderPaths.signature === state.topologySignature)
            return state.nodeRenderPaths;

        const groups = new Map();
        const centers = new Path2D();
        for (const node of state.nodes) {
            const color = colors[node.kind];
            let path = groups.get(color);
            if (!path) {
                path = new Path2D();
                groups.set(color, path);
            }
            const radius = node.r / Math.max(.55, Math.min(1.4, zoom));
            appendNodePath(path, node, radius);
            if (["core", "neighbor"].includes(node.kind)) {
                centers.moveTo(node.x + radius * .32, node.y);
                centers.arc(node.x, node.y, radius * .32, 0, Math.PI * 2);
            }
        }

        state.nodeRenderPaths = {
            zoom,
            signature: state.topologySignature,
            groups: Array.from(groups, ([color, path]) => ({color, path})),
            centers
        };
        return state.nodeRenderPaths;
    }

    /** Return the public type label shown beneath a node identity. */
    function nodeTypeLabel(node) {
        if (node.kind === "core") return "ROOT FNE";
        if (node.kind === "neighbor") return "FNE";
        if (node.kind === "site") return node.channelCount > 10 && !node.expanded ? `${node.channelCount} VCs · CLICK TO EXPAND` : `${node.channelCount || 0} VCs`;
        if (node.kind === "console") return "CONSOLE";
        if (node.kind === "control") return enhancedVoice(node.raw?.channelStatus || node.raw?.config) ? "ENH. VOICE" : "CONTROL CHANNEL";
        if (node.kind === "channel") return "VOICE CHANNEL";
        return "PEER";
    }

    /** Paint camera-dependent structural paths only after layout or camera changes. */
    function drawStructuralLayer(width, height, ratio) {
        const targetWidth = Math.round(width * ratio);
        const targetHeight = Math.round(height * ratio);
        if (backgroundCanvas.width !== targetWidth || backgroundCanvas.height !== targetHeight) {
            backgroundCanvas.width = targetWidth;
            backgroundCanvas.height = targetHeight;
            backgroundDirty = true;
        }
        if (!backgroundDirty || !state.backgroundPaths)
            return;

        backgroundCtx.setTransform(ratio, 0, 0, ratio, 0, 0);
        backgroundCtx.clearRect(0, 0, width, height);
        backgroundCtx.save();
        backgroundCtx.translate(width / 2, height / 2);
        backgroundCtx.scale(state.camera.zoom, state.camera.zoom);
        backgroundCtx.translate(-state.camera.x, -state.camera.y);
        backgroundCtx.setLineDash([7 / state.camera.zoom, 7 / state.camera.zoom]);
        for (const entry of state.backgroundPaths.orbits) {
            backgroundCtx.strokeStyle = entry.color;
            backgroundCtx.globalAlpha = entry.alpha;
            backgroundCtx.lineWidth = entry.width / state.camera.zoom;
            backgroundCtx.stroke(entry.path);
        }
        backgroundCtx.setLineDash([]);
        for (const entry of state.backgroundPaths.links) {
            backgroundCtx.strokeStyle = entry.color;
            backgroundCtx.globalAlpha = entry.alpha;
            backgroundCtx.lineWidth = entry.width / state.camera.zoom;
            backgroundCtx.stroke(entry.path);
        }
        backgroundCtx.restore();
        backgroundDirty = false;
        if (backgroundPanCommitPending) {
            backgroundPanX = 0;
            backgroundPanY = 0;
            backgroundPanCommitPending = false;
            backgroundCanvas.style.transform = "";
        }
    }

    /** Animation-frame callback that paints the complete current scene. */
    function draw(timestamp) {
        renderFrame = null;
        if (fpsWindowStartedAt === null || timestamp - fpsWindowStartedAt > 2000) {
            fpsWindowStartedAt = timestamp;
            fpsWindowFrames = 0;
        } else
            fpsWindowFrames += 1;
        const fpsElapsed = timestamp - fpsWindowStartedAt;
        if (fpsElapsed >= 500) {
            fpsCounter.textContent = `${Math.round(fpsWindowFrames * 1000 / fpsElapsed)} FPS`;
            fpsWindowStartedAt = timestamp;
            fpsWindowFrames = 0;
        }

        const width = canvas.clientWidth;
        const height = canvas.clientHeight;
        const constrained = Number(navigator.hardwareConcurrency || 4) <= 4 || state.nodes.length > 140;
        const maximumRatio = constrained ? 1.25 : 1.75;
        const pixelBudgetRatio = Math.sqrt(4500000 / Math.max(1, width * height));
        const ratio = Math.min(devicePixelRatio || 1, maximumRatio, Math.max(1, pixelBudgetRatio));
        const simplifiedRendering = constrained || state.camera.zoom < .55 || width * height > 2500000;

        if (canvas.width !== Math.round(width * ratio) || canvas.height !== Math.round(height * ratio)) {
            canvas.width = Math.round(width * ratio);
            canvas.height = Math.round(height * ratio);
            ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
        }
        drawStructuralLayer(width, height, ratio);

        ctx.clearRect(0, 0, width, height);

        // Integrate the complete visible elapsed time so animation speed does
        // not depend on frame rate while Firefox is zooming or under load.
        const elapsedSeconds = state.lastAnimationTimestamp === null ? 0 : Math.max(0, timestamp - state.lastAnimationTimestamp) / 1000;
        state.lastAnimationTimestamp = timestamp;

        // Directional line motion is lightweight enough for both detail modes;
        // the particle pulses remain exclusive to Fancy.
        if (!reducedMotion) {
            // Bound the phase to one screen-pixel dash cycle. Firefox can
            // otherwise retain native stroke state for ever-growing offsets.
            state.dashDistance = (state.dashDistance + elapsedSeconds * 24) % 30;
            if (fancyAnimations())
                state.trafficDistance += elapsedSeconds * trafficPulseSpeed / state.camera.zoom;
        }

        ctx.save();
        ctx.translate(width / 2, height / 2);
        ctx.scale(state.camera.zoom, state.camera.zoom);
        ctx.translate(-state.camera.x, -state.camera.y);
        ctx.setLineDash([7 / state.camera.zoom, 7 / state.camera.zoom]);

        if (!state.backgroundPaths) {
            // Path2D is unavailable only on older browsers; retain the direct fallback.
            for (const orbit of state.orbits) {
                const fneOrbit = orbit.kind === "fne";
                ctx.strokeStyle = fneOrbit ? colors.fneOrbit : colors.orbit;
                ctx.globalAlpha = fneOrbit ? .72 : .82;
                ctx.lineWidth = (fneOrbit ? 1.45 : 1.05) / state.camera.zoom;
                ctx.beginPath();
                if (orbit.kind === "spiral") {
                    for (let angle = 0; angle <= orbit.maxAngle + .04; angle += .08) {
                        const radius = orbit.startRadius + orbit.radialStep * angle;
                        const renderedAngle = angle + (orbit.startAngle ?? -Math.PI / 2);
                        const x = orbit.x + Math.cos(renderedAngle) * radius;
                        const y = orbit.y + Math.sin(renderedAngle) * radius;
                        if (!angle) ctx.moveTo(x, y);
                        else ctx.lineTo(x, y);
                    }
                } else {
                    ctx.arc(orbit.x, orbit.y, orbit.radius, 0, Math.PI * 2);
                }
                ctx.stroke();
            }
            ctx.setLineDash([]);
            for (const link of state.links)
                drawPolyline(link.renderNodes || [link.from, link.to], connectionColor(link), (link.kind === "fne" ? 1.8 : 1.15) / state.camera.zoom, link.kind === "fne" ? .9 : .78, false);
        }

        // Structural orbits use dashes, but nodes and effect geometry start solid.
        ctx.setLineDash([]);
        ctx.globalAlpha = 1;

        const underEffectsActive = fancyAnimations() && runEffects("frameUnder", ctx, timestamp, elapsedSeconds);

        const trafficFlows = renderableTrafficFlows();
        const reservedTrunkLabels = [];

        if (typeof Path2D === "function") {
            drawSimplifiedTraffic(trafficFlows, timestamp);
        } else {
            // Retain a direct fallback for browsers without Path2D support.
            for (const flow of trafficFlows)
                drawTrafficFlow(flow, reservedTrunkLabels, "track");
            for (const flow of trafficFlows)
                drawTrafficFlow(flow, reservedTrunkLabels, "pulses");
        }

        if (fancyAnimations()) drawTransientPulses(timestamp, simplifiedRendering);

        const showAllLabels = state.camera.zoom >= .52 || state.nodes.length < 45;

        const activityState = renderActivityState(trafficFlows);
        // Reuse the last native Path2D batch during wheel/pinch zoom. Rebuilding
        // it for every fractional zoom value causes retained graphics resources
        // and lasting frame-rate degradation in Firefox.
        const batchedNodes = typeof Path2D !== "function" ? null
            : state.zooming && state.nodeRenderPaths ? state.nodeRenderPaths
                : cachedNodeRenderPaths();
        const viewportPadding = 90 / state.camera.zoom;
        const viewport = {
            left: state.camera.x - width / (2 * state.camera.zoom) - viewportPadding,
            right: state.camera.x + width / (2 * state.camera.zoom) + viewportPadding,
            top: state.camera.y - height / (2 * state.camera.zoom) - viewportPadding,
            bottom: state.camera.y + height / (2 * state.camera.zoom) + viewportPadding
        };
        if (batchedNodes) {
            ctx.fillStyle = "#171717";
            ctx.lineWidth = 1.8 / state.camera.zoom;
            for (const group of batchedNodes.groups) {
                ctx.fill(group.path);
                ctx.strokeStyle = group.color;
                ctx.stroke(group.path);
            }
            ctx.fillStyle = colors.neighbor;
            ctx.fill(batchedNodes.centers);
        }

        // draw nodes and their labels
        for (const node of state.nodes) {
            if (node.x < viewport.left || node.x > viewport.right || node.y < viewport.top || node.y > viewport.bottom)
                continue;
            const activity = activityState.nodes.get(node.id) || null;
            const typeRingColor = activityTypeRingColor(node, activity);
            const glowActivity = activity || activityState.sites.get(node.id) || null;
            const carryingTraffic = Boolean(glowActivity);
            const color = activity ? colors[activity] : colors[node.kind];
            const nodeRadius = node.r / Math.max(.55, Math.min(1.4, state.camera.zoom));
            if (!batchedNodes || carryingTraffic || node.id === state.selected) {
                ctx.save();
                ctx.shadowColor = glowActivity ? colors[glowActivity] : color;
                ctx.shadowBlur = fancyAnimations() ? (carryingTraffic ? 14 : simplifiedRendering ? 0 : node.kind === "core" ? 10 : 6) / state.camera.zoom : 0;
                ctx.fillStyle = "#171717";
                ctx.strokeStyle = color;
                ctx.lineWidth = (node.id === state.selected ? 3 : 1.8) / state.camera.zoom;
                nodePath(node, nodeRadius);
                ctx.fill();
                ctx.stroke();

                // draw a center dot for core and neighbor nodes
                if (["core", "neighbor"].includes(node.kind)) {
                    ctx.shadowBlur = 0;
                    ctx.fillStyle = colors.neighbor;
                    ctx.beginPath();
                    ctx.arc(node.x, node.y, nodeRadius * .32, 0, Math.PI * 2);
                    ctx.fill();
                }
                ctx.restore();
            }

            if (typeRingColor) {
                ctx.save();
                ctx.strokeStyle = typeRingColor;
                ctx.lineWidth = 1.35 / state.camera.zoom;
                ctx.setLineDash([3 / state.camera.zoom, 3 / state.camera.zoom]);
                ctx.beginPath();
                ctx.arc(node.x, node.y, nodeRadius + 4 / state.camera.zoom, 0, Math.PI * 2);
                ctx.stroke();
                ctx.restore();
            }

            // show node names beneath the nodes
            if (!showAllLabels && ["peer", "console", "channel"].includes(node.kind) && !carryingTraffic && node.id !== state.selected)
                continue;

            const fontScale = 1 / Math.max(.62, Math.min(1.35, state.camera.zoom));
            ctx.fillStyle = color;
            ctx.font = `700 ${node.kind === "core" ? 13 : 11}px ui-monospace, monospace`;
            ctx.textAlign = "center";
            ctx.save();
            ctx.translate(node.x, node.y + nodeRadius + 15 * fontScale);
            ctx.scale(fontScale, fontScale);
            ctx.fillText(node.name, 0, 0);
            ctx.restore();

            // show activity or node type labels beneath the node
            if (!["peer", "console", "channel"].includes(node.kind) || state.camera.zoom > .75 || carryingTraffic || node.id === state.selected) {
                ctx.fillStyle = activity ? colors[activity] : colors.dim;
                ctx.font = "10px ui-monospace, monospace";
                ctx.save();
                ctx.translate(node.x, node.y + nodeRadius + 29 * fontScale);
                ctx.scale(fontScale, fontScale);
                ctx.fillText(activity === "origin" ? "TRANSMITTING" : activity === "receive" ? "RECEIVING" : nodeTypeLabel(node), 0, 0);
                ctx.restore();
            }
        }

        // draw traffic flow labels above the nodes
        layoutTrafficLabels(trafficFlows);
        for (const flow of trafficFlows)
            drawTrafficFlow(flow, reservedTrunkLabels, "label");

        const overEffectsActive = fancyAnimations() && runEffects("frameOver", ctx, timestamp, elapsedSeconds);
        ctx.restore();

        const topEffectsActive = fancyAnimations() && runEffects("frameTop", ctx, timestamp, elapsedSeconds);
        const trafficAnimating = !reducedMotion && trafficFlows.length > 0;
        const trunkRetractionAnimating = fancyAnimations() && !reducedMotion && Array.from(trunkRevealStates.values()).some((reveal) => reveal.clearing);
        const pingsAnimating = fancyAnimations() && (state.pulses.length > 0 || state.pendingPulses.length > 0);
        if (trafficAnimating || trunkRetractionAnimating || pingsAnimating || underEffectsActive || overEffectsActive || topEffectsActive)
            requestRender();
    }

    /** Return FNEs and their local inventory in depth-first hierarchy order. */
    function orderedRosterNodes() {
        const children = new Map();
        for (const node of state.nodes) {
            const key = String(node.parent ?? "");
            if (!children.has(key))
                children.set(key, []);
            children.get(key).push(node);
        }

        const ordered = [];
        const visited = new Set();
        const appendLocal = (node, depth) => {
            if (visited.has(node.id))
                return;
            visited.add(node.id);
            if (node.kind !== "site")
                ordered.push({node, depth});
            for (const child of children.get(String(node.id)) || [])
                if (!["core", "neighbor"].includes(child.kind)) appendLocal(child, depth);
        };
        const appendFne = (fne, depth) => {
            if (visited.has(fne.id))
                return;
            visited.add(fne.id);
            ordered.push({node: fne, depth});
            const directChildren = children.get(String(fne.id)) || [];
            for (const child of directChildren)
                if (!["core", "neighbor"].includes(child.kind)) appendLocal(child, depth + 1);
            for (const child of directChildren)
                if (["core", "neighbor"].includes(child.kind)) appendFne(child, depth + 1);
        };

        const root = state.nodes.find((node) => node.kind === "core");
        if (root)
            appendFne(root, 0);
        for (const node of state.nodes)
            if (!visited.has(node.id) && ["core", "neighbor"].includes(node.kind)) appendFne(node, 0);
        for (const node of state.nodes)
            if (!visited.has(node.id)) appendLocal(node, 0);
        return ordered;
    }

    /** Rebuild the filterable FNE/peer/channel roster from visible layout nodes. */
    function renderPeers() {
        const query = document.getElementById("topology-filter").value.trim().toLowerCase();
        const peers = orderedRosterNodes().filter(({node}) => !query || node.name.toLowerCase().includes(query) || String(node.id).includes(query));
        const callIndexes = activeCallIndexes(renderableTrafficFlows());
        document.getElementById("topology-peer-list").innerHTML = peers.map(({node, depth}) => {
            const activity = nodeActivity(node, callIndexes);
            const enhancedChannel = node.kind === "control" && enhancedVoice(node.raw?.channelStatus || node.raw?.config);
            const type = node.kind === "core" ? "Root FNE" : node.kind === "neighbor" ? "Neighbor FNE" : node.kind === "console" ? "Console" : node.kind === "control" ? (enhancedChannel ? "ENH. VOICE" : "Control channel") : node.kind === "channel" ? "Voice channel" : "Peer";
            const rosterType = ["core", "neighbor"].includes(node.kind) ? "fne" : node.kind === "console" ? "console" : enhancedChannel ? "enhanced" : node.kind === "control" ? "control" : "peer";
            const payload = node.raw?.channelStatus || {};
            const mode = {
                1: "DMR",
                2: "P25",
                3: "NXDN"
            }[Number(payload.state)] || "—";
            const channel = payload.channelId === undefined && payload.channelNo === undefined ? "—" : `${payload.channelId ?? "—"}-${payload.channelNo ?? "—"}`;
            const rfss = Number(payload.p25RfssId);
            const site = Number(payload.siteId);
            const siteLabel = rfss > 0 && site > 0 ? `${rfss.toString(16).toUpperCase()}-${site.toString(16).toUpperCase().padStart(2, "0")}` : "—";
            const source = Number(payload.lastSrcId);
            const destination = Number(payload.lastDstId);
            const traffic = source > 0 || destination > 0 ? `${source > 0 ? `RID ${source}` : "RID —"} → ${destination > 0 ? `TG ${destination}` : "TG —"}` : "—";
            const lastSeen = Number(node.raw?.channelLastSeen);
            const age = lastSeen > 0 ? Math.max(0, Date.now() / 1000 - lastSeen) : null;
            const seen = age === null ? "—" : age < 60 ? `${Math.round(age)}s ago` : age < 3600 ? `${Math.floor(age / 60)}m ago` : `${Math.floor(age / 3600)}h ago`;
            const details = ["core", "neighbor"].includes(node.kind) ? "" : `<div class="topology-peer-details"><span><small>Mode</small>${escapeHtml(mode)}</span><span><small>Channel</small>${escapeHtml(channel)}</span><span><small>Site</small>${escapeHtml(siteLabel)}</span><span class="topology-peer-traffic"><small>Last traffic</small>${escapeHtml(traffic)}</span><span><small>Updated</small>${escapeHtml(seen)}</span></div>`;
            return `<button class="topology-peer-card topology-peer-${rosterType}${node.id === state.selected ? " selected" : ""}" data-peer-id="${node.id}" style="--topology-roster-depth:${depth}"><strong>${escapeHtml(node.name)}</strong><span>${type}</span>${activity === "origin" ? '<span class="on-air">● TRANSMITTING</span>' : activity === "receive" ? '<span class="receiving">● RECEIVING</span>' : ""}${details}</button>`;
        }).join("") || '<p class="topology-muted">No matching peers.</p>';

        runEffects("roster", peers.map(({node}) => node));
    }

    /** Keep the secondary DOM roster current without competing with canvas frames. */
    function schedulePeerRender() {
        if (peerRenderTimer !== null)
            return;

        const render = () => {
            peerRenderTimer = null;
            renderPeers();
        };
        if (typeof requestIdleCallback === "function")
            peerRenderTimer = requestIdleCallback(render, {timeout: 4000});
        else
            peerRenderTimer = setTimeout(render, 2500);
    }

    /** Refresh only live TX/RX badges without rebuilding the complete roster. */
    function refreshPeerActivity() {
        const callIndexes = activeCallIndexes(renderableTrafficFlows());
        for (const card of document.querySelectorAll("#topology-peer-list .topology-peer-card[data-peer-id]")) {
            const id = card.dataset.peerId;
            const node = state.byId.get(id) || state.byId.get(Number(id));
            const activity = node ? nodeActivity(node, callIndexes) : null;
            const current = card.querySelector(".on-air, .receiving");
            if (!activity) {
                current?.remove();
                continue;
            }

            const className = activity === "origin" ? "on-air" : "receiving";
            const markup = activity === "origin" ? "● TRANSMITTING" : "● RECEIVING";
            if (current?.classList.contains(className))
                continue;

            const badge = document.createElement("span");
            badge.className = className;
            badge.textContent = markup;
            current?.remove();
            card.insertBefore(badge, card.querySelector(".topology-peer-details"));
        }
    }

    /** Coalesce high-rate call/channel changes into one lightweight roster pass. */
    function schedulePeerActivityRefresh() {
        if (peerActivityTimer !== null)
            return;
        peerActivityTimer = setTimeout(() => {
            peerActivityTimer = null;
            refreshPeerActivity();
        }, 120);
    }

    // ---------------------------------------------------------------------
    // Snapshot and live-data synchronization
    // ---------------------------------------------------------------------

    /** Replace routing indexes cooperatively without exposing partial state. */
    async function updateAffiliations(snapshot) {
        const affiliations = new Map();
        const sourcePeers = new Map();
        const talkgroupRules = new Map();
        let yieldDeadline = performance.now() + 4;

        const yieldIfNeeded = async () => {
            await yieldToRenderer();
            yieldDeadline = performance.now() + 4;
        };

        // index affiliated peers by talkgroup
        for (const entry of list(snapshot.affiliations, ["affiliations"])) {
            const id = Number(entry.peerId);
            if (!id) continue;
            for (const tgid of entry.tgids || []) {
                const key = Number(tgid);
                const peers = affiliations.get(key) || [];
                peers.push(id);
                affiliations.set(key, peers);
            }
            if (performance.now() >= yieldDeadline)
                await yieldIfNeeded();
        }

        // index source peers by source ID
        for (const entry of list(snapshot.sourcePeers, ["sourcePeers"])) {
            const srcId = Number(entry.srcId);
            const id = Number(entry.peerId);
            if (srcId && id) sourcePeers.set(srcId, id);
            if (performance.now() >= yieldDeadline)
                await yieldIfNeeded();
        }

        // index talkgroup rules by talkgroup and slot
        const rulesByTgid = new Map();
        for (const rule of list(snapshot.talkgroups, ["talkgroups"])) {
            const tgid = Number(rule.tgid);
            const slot = Number(rule.slot ?? 0);
            if (!tgid) continue;
            talkgroupRules.set(`${tgid}:${slot}`, rule);
            if (!rulesByTgid.has(tgid)) rulesByTgid.set(tgid, rule);
            else rulesByTgid.set(tgid, null);
            if (performance.now() >= yieldDeadline)
                await yieldIfNeeded();
        }

        // add a wildcard rule only when a talkgroup has exactly one rule
        for (const [tgid, rule] of rulesByTgid)
            if (rule) talkgroupRules.set(`${tgid}:*`, rule);

        state.affiliations = affiliations;
        state.sourcePeers = sourcePeers;
        state.talkgroupRules = talkgroupRules;

        // backfill missing call peer IDs after atomically swapping the indexes.
        for (const call of state.calls.values()) {
            if (!Number(call.peerId)) call.peerId = sourcePeers.get(Number(call.srcId));
            if (performance.now() >= yieldDeadline)
                await yieldIfNeeded();
        }

        invalidateTrafficFlows();
    }

    /**
     * Mirror REST grants into the call map when SysView has not supplied a
     * richer event for the same source and destination.
     */
    function syncGrantCalls(grants) {
        const live = new Set();
        let changed = false;
        const now = performance.now();

        // expire recent call-end markers so grants can be accepted again
        for (const [key, expiresAt] of state.recentCallEnds)
            if (expiresAt <= now) state.recentCallEnds.delete(key);

        // track grants that are still active so stale REST calls can be removed
        for (const grant of grants) {
            const sourcePeer = Number(grant.peerId);
            const destination = Number(grant.dstId ?? grant.tgid);
            if (!sourcePeer || !destination)
                continue;

            const key = `rest:${sourcePeer}:${destination}`;
            live.add(key);

            // ignore grants for calls that have recently ended
            if (state.recentCallEnds.has(`${sourcePeer}:${destination}`)) {
                changed = state.calls.delete(key) || changed;
                continue;
            }

            // prefer SysView calls over REST grants for the same source and destination
            const hasSysViewCall = Array.from(state.calls.values()).some((call) => call.source !== "rest" && Number(call.peerId) === sourcePeer && Number(call.dstId) === destination);
            if (hasSysViewCall) {
                changed = state.calls.delete(key) || changed;
            } else if (!state.calls.has(key)) {
                const call = {
                    ...grant,
                    peerId: sourcePeer,
                    dstId: destination,
                    group: true,
                    source: "rest"
                };

                state.calls.set(key, call);

                runEffects("callStart", call);

                changed = true;
            }
        }

        // remove REST calls that are no longer present in the grant list
        for (const [key, call] of [...state.calls]) {
            if (call.source !== "rest" || live.has(key))
                continue;

            const routes = callRoutes().filter((route) => callMatchesGrant(route.call, call));
            state.calls.delete(key);

            runEffects("callEnd", call, routes);

            changed = true;
        }

        if (changed)
            invalidateTrafficFlows();
    }

    /** Return the channel membership/configuration signature that affects layout. */
    function channelStructureSignature() {
        return Array.from(state.channelTiles.values()).map((tile) => {
            const payload = tile.payload || {};
            return [tile.peerId, tile.uniqueId, payload.peerId ?? null, payload.p25RfssId ?? null, payload.siteId ?? null,
                enabled(payload.vControl), enabled(payload.dmrTSCCEnable), enabled(payload.dmrCC), enabled(payload.p25CtrlEnable),
                enabled(payload.p25CC), enabled(payload.nxdnCtrlEnable), enabled(payload.nxdnCC)
            ];
        }).sort((first, second) => String(first[0]).localeCompare(String(second[0])) || String(first[1]).localeCompare(String(second[1]))).map((entry) => entry.join(":"))
            .join("|");
    }

    /** Return the SysView fields that can alter traffic routing or direction. */
    function channelTrafficSignature() {
        const activeDestinations = new Set(routingCalls().map((call) => Number(call.dstId ?? call.tgid)).filter((destination) => destination > 0));
        return Array.from(state.channelTiles.values()).map((tile) => {
            const payload = tile.payload || {};
            const destination = Number(payload.lastDstId);
            if (!enabled(payload.tx) || !activeDestinations.has(destination))
                return null;
            return [tile.peerId, tile.uniqueId, destination].join(":");
        }).filter(Boolean).sort().join("|");
    }

    /** Invalidate cached routes only when live channel traffic fields change. */
    function detectChannelTrafficChanges() {
        const signature = channelTrafficSignature();
        if (state.channelTrafficSignature === signature)
            return false;

        state.channelTrafficSignature = signature;

        invalidateTrafficFlows();
        return true;
    }

    /** Return a stable signature for REST fields that can change node placement. */
    function topologyStructureSignature(snapshot) {
        const layoutConfig = (peer) => {
            const config = peer.config || {};
            return [
                peerName(peer),
                enabled(config.consolePeer),
                enabled(config.conventionalPeer),
                enabled(config.dmrTSCCEnable),
                enabled(config.dmrCC),
                enabled(config.p25CtrlEnable),
                enabled(config.p25CC),
                enabled(config.nxdnCtrlEnable),
                enabled(config.nxdnCC)
            ];
        };
        const treeEntry = (entry) => ({
            id: Number(entry.id ?? entry.peerId ?? 0),
            name: String(entry.identity || entry.name || ""),
            children: list(entry.children, ["children"]).map(treeEntry).sort((first, second) => first.id - second.id)
        });
        const peers = list(snapshot.peers, ["peers", "peerList"]).map((peer) => ({
            id: peerId(peer),
            parent: Number(peer.parentPeerId || 0),
            voiceChannels: Array.isArray(peer.voiceChannels) ? peer.voiceChannels.map(Number).sort((a, b) => a - b) : [],
            layout: layoutConfig(peer)
        })).sort((first, second) => first.id - second.id);

        return JSON.stringify({
            peers,
            tree: list(snapshot.spanningTree, ["masterTree"]).map(treeEntry).sort((first, second) => first.id - second.id),
            channels: channelStructureSignature()
        });
    }

    /** Refresh status-bearing node data without rebuilding world geometry. */
    function refreshLiveNodeData(snapshot) {
        const stats = new Map(list(snapshot.stats, ["peerStats"]).map((item) => [peerId(item), item]));
        const peers = new Map(list(snapshot.peers, ["peers", "peerList"]).map((peer) => [peerId(peer), peer]));

        // refresh peer data and statistics on existing nodes without rebuilding the layout
        for (const node of state.nodes) {
            const id = Number(node.id);
            const peer = peers.get(id);
            if (peer && ["peer", "console", "control", "channel", "neighbor"].includes(node.kind)) {
                node.raw = {
                    ...peer,
                    stat: stats.get(id) || null,
                    topologyRole: node.raw?.topologyRole,
                    virtualChannel: node.raw?.virtualChannel,
                    routePeerId: node.raw?.routePeerId,
                    channelStatus: node.raw?.channelStatus,
                    channelLastSeen: node.raw?.channelLastSeen
                };
            }
        }

        refreshChannelNodeState();
        requestRender();
    }

    /** Copy current SysView payloads into existing channel nodes in place. */
    function refreshChannelNodeState() {
        state.activityRenderCache = null;
        const tilesByChannelPeer = new Map();

        // index channel tiles by peer ID for nodes without an exact peer:uniqueId match
        for (const tile of state.channelTiles.values()) {
            const channelPeer = Number(tile.payload?.peerId);
            if (channelPeer) tilesByChannelPeer.set(channelPeer, tile);
        }

        // update channel status and last-seen data on existing nodes without rebuilding the layout
        for (const node of state.nodes) {
            if (!["peer", "console", "control", "channel"].includes(node.kind))
                continue;

            let tile = null;
            const virtualMatch = String(node.id).match(/^vc:(\d+):(.+)$/);
            if (virtualMatch)
                tile = state.channelTiles.get(`${virtualMatch[1]}:${virtualMatch[2]}`);
            else
                tile = state.channelTiles.get(`${node.id}:${node.id}`);

            if (!tile)
                tile = tilesByChannelPeer.get(Number(node.id));

            if (tile && node.raw) {
                node.raw.channelStatus = tile.payload || {};
                node.raw.channelLastSeen = Number(tile.lastSeen || 0);
            }
        }
        requestRender();
    }

    /** Size both ticker copies and maintain a constant approximate scroll speed. */
    function sizeGrantTicker() {
        const grantList = document.getElementById("topology-grants");
        const groups = grantList.querySelectorAll(".topology-grant-group");
        const track = grantList.querySelector(".topology-grant-track");

        if (!groups.length || !track)
            return;

        for (const group of groups)
            group.style.minWidth = `${Math.ceil(grantList.clientWidth)}px`;

        track.style.setProperty("--topology-ticker-duration", `${Math.max(12, groups[0].offsetWidth / 55).toFixed(2)}s`);
    }

    /** Apply one REST/SSE snapshot and refresh layout and summary controls. */
    async function renderSnapshot(incomingSnapshot) {
        const firstSnapshot = !state.snapshot;
        const snapshot = firstSnapshot ? incomingSnapshot : {
            ...state.snapshot,
            ...incomingSnapshot
        };
        state.snapshot = snapshot;
        updateRoutingGrants(incomingSnapshot);

        const routingChanged = firstSnapshot || ["affiliations", "sourcePeers", "talkgroups"]
            .some((section) => Object.hasOwn(incomingSnapshot, section));
        if (routingChanged)
            await updateAffiliations(snapshot);

        await yieldToRenderer();

        // Once the websocket has delivered channel state, do not overwrite it
        // with the slightly older copy embedded in the periodic REST snapshot.
        if (!state.sysViewChannelsLive && Array.isArray(snapshot.channels)) {
            state.channelTiles.clear();
            for (const tile of snapshot.channels) {
                const peer = Number(tile.peerId);
                const unique = Number(tile.uniqueId);
                if (peer > 0 && Number.isFinite(unique)) state.channelTiles.set(`${peer}:${unique}`, tile);
            }
            rebuildChannelStatusIndex();
            detectChannelTrafficChanges();
        }

        const structuralDataReceived = firstSnapshot ||
            Object.hasOwn(incomingSnapshot, "peers") ||
            Object.hasOwn(incomingSnapshot, "spanningTree") ||
            (!state.sysViewChannelsLive && Object.hasOwn(incomingSnapshot, "channels"));
        let structureChanged = false;
        if (structuralDataReceived) {
            const structureSignature = topologyStructureSignature(snapshot);
            structureChanged = structureSignature !== state.layoutDataSignature;
            state.layoutDataSignature = structureSignature;
        }

        // rebuild the layout only when the topology structure changes; otherwise refresh live node data
        if (firstSnapshot || structureChanged)
            layout(snapshot, firstSnapshot);
        else
            refreshLiveNodeData(snapshot);

        await yieldToRenderer();

        const peers = list(snapshot.peers, ["peers", "peerList"]);
        const grants = list(snapshot.grants, ["grants", "grantList"]);

        detectPingPulses();
        syncGrantCalls(grants);

        await yieldToRenderer();

        document.getElementById("topology-peer-count").textContent = peers.length;
        document.getElementById("topology-grant-count").textContent = grants.length;
        document.getElementById("topology-aff-count").textContent = Number(snapshot.affiliationCount || 0);
        const summaryStats = snapshot.stats || {};
        const setSummary = (id, value) => {
            const numeric = Number(value);
            document.getElementById(id).textContent = Number.isFinite(numeric) ? numeric.toLocaleString() : "—";
        };
        setSummary("topology-call-count", summaryStats.totalCallsProcessed);
        setSummary("topology-collision-count", summaryStats.totalCallCollisions);
        setSummary("topology-rid-count", summaryStats.ridTotalEntries);
        setSummary("topology-tg-count", summaryStats.tgTotalEntries);
        document.getElementById("topology-version").textContent = String(snapshot.version?.version || snapshot.version?.appVersion || "System FNE");

        state.grants = new Map(grants.map((grant) => [grantKey(grant), grant]));

        // clear the selected grant if it is no longer active
        if (state.selectedGrant && !state.grants.has(grantKey(state.selectedGrant))) {
            state.selectedGrant = null;
            invalidateTrafficFlows();
        }

        const grantRenderSignature = JSON.stringify({
            grants: grants.map((grant) => [grantKey(grant), grant.dstId ?? grant.tgid ?? null, grant.srcId ?? null]),
            selected: state.selectedGrant ? grantKey(state.selectedGrant) : null
        });

        if (state.grantRenderSignature !== grantRenderSignature) {
            const grantButtons = (duplicate = false) => grants.map((grant) => {
                const key = grantKey(grant);
                const selected = state.selectedGrant && grantKey(state.selectedGrant) === key;
                return `<button type="button" class="topology-grant${selected ? " selected" : ""}" data-grant-key="${escapeHtml(key)}" aria-pressed="${selected ? "true" : "false"}"${duplicate ? ' tabindex="-1"' : ""} title="${selected ? "Show all active calls" : "Show only this call"}">TG ${escapeHtml(grant.dstId ?? grant.tgid ?? "—")} · RID ${escapeHtml(grant.srcId ?? "—")}</button>`;
            }).join("");
            const primaryGrants = grantButtons();
            const grantMarkup = primaryGrants ? `<div class="topology-grant-track"><div class="topology-grant-group">${primaryGrants}</div><div class="topology-grant-group" aria-hidden="true">${grantButtons(true)}</div></div>` : '<span class="topology-grant-empty">No active grants</span>';

            // Wrapping grant buttons can toggle the page scrollbar, which some
            // browsers report as a viewport resize. Preserve the map camera.
            state.grantRenderSignature = grantRenderSignature;
            state.ignoreResizeUntil = Math.max(state.ignoreResizeUntil, performance.now() + 500);
            document.getElementById("topology-grants").innerHTML = grantMarkup;
            sizeGrantTicker();
        }

        state.restApiOnline = Boolean(snapshot.online);
        refreshHeaderStatus();

        runEffects("snapshot", snapshot);
        requestRender();
    }

    /** Yield a completed update phase so the browser can paint an animation frame. */
    function yieldToRenderer() {
        if (document.hidden)
            return new Promise((resolve) => setTimeout(resolve, 0));
        return new Promise((resolve) => requestAnimationFrame(() => setTimeout(resolve, 0)));
    }

    /** Update the live clock and report only degraded topology data sources. */
    function refreshHeaderStatus() {
        document.getElementById("topology-clock").textContent = new Date().toLocaleTimeString("en-US", {hour12: false});

        const status = document.getElementById("topology-link-state");
        const issues = [];
        const snapshotAge = state.lastRestSnapshotAt ? (Date.now() - state.lastRestSnapshotAt) / 1000 : null;
        if (!state.restStreamConnected)
            issues.push("Topology snapshot reconnecting");
        else if (snapshotAge === null)
            issues.push("Waiting for topology snapshot");
        else if (snapshotAge > 35)
            issues.push(`Topology snapshot delayed · ${Math.floor(snapshotAge)}s`);
        else if (state.restApiOnline === false)
            issues.push("FNE REST API unreachable");

        if (!state.sysViewSocketConnected)
            issues.push("WebSocket disconnected");
        else if (state.sysViewState !== "connected")
            issues.push(`SysView ${state.sysViewState}`);

        status.textContent = issues.join(" · ");
        status.hidden = issues.length === 0;
        status.classList.toggle("error", issues.some((issue) => /unreachable|disconnected/i.test(issue)));
    }

    /** Coalesce REST updates and apply only one snapshot at a time. */
    async function queueRestSnapshot(snapshot) {
        pendingRestSnapshot = pendingRestSnapshot ? {
            ...pendingRestSnapshot,
            ...snapshot
        } : snapshot;
        if (applyingRestSnapshot)
            return;

        applyingRestSnapshot = true;
        try {
            while (pendingRestSnapshot) {
                const nextSnapshot = pendingRestSnapshot;
                pendingRestSnapshot = null;
                try {
                    await renderSnapshot(nextSnapshot);
                } catch (_) {
                    /* wait for the next snapshot */
                }
            }
        } finally {
            applyingRestSnapshot = false;
        }
    }

    /** Open the public topology SSE stream; EventSource handles reconnection. */
    function connectRest() {
        if (restStream)
            return;
        const stream = new EventSource(`${rootPath}/stream/topology`);
        restStream = stream;

        if (snapshotWorker) {
            snapshotWorker.onmessage = (event) => {
                if (event.data?.snapshot) {
                    state.lastRestSnapshotAt = Number(event.data.snapshot.fetchedAt) || Date.now();
                    state.restStreamConnected = true;
                    queueRestSnapshot(event.data.snapshot);
                    refreshHeaderStatus();
                }
            };
            snapshotWorker.onerror = () => {
                snapshotWorker?.terminate();
                snapshotWorker = null;
            };
        }

        // Parse snapshots off-thread when possible; retain a safe fallback for
        // browsers or content-security policies that do not permit workers.
        stream.onmessage = (event) => {
            if (restStream !== stream)
                return;
            if (snapshotWorker) {
                snapshotWorker.postMessage(event.data);
                return;
            }

            try {
                const snapshot = JSON.parse(event.data);
                state.lastRestSnapshotAt = Number(snapshot.fetchedAt) || Date.now();
                state.restStreamConnected = true;
                queueRestSnapshot(snapshot);
                refreshHeaderStatus();
            } catch (_) {
                /* wait for next snapshot */
            }
        };

        stream.onopen = () => {
            if (restStream !== stream)
                return;
            state.restStreamConnected = true;
            refreshHeaderStatus();
        };

        // mark the REST stream as reconnecting when EventSource reports an error
        stream.onerror = () => {
            if (restStream !== stream)
                return;
            state.restStreamConnected = false;
            refreshHeaderStatus();
        };
    }

    /** Stop the per-viewer SSE fallback after shared WebSocket snapshots resume. */
    function disconnectRest() {
        const stream = restStream;
        restStream = null;
        stream?.close();
    }

    /** Merge a batch of SysView states; relayout only when membership changes. */
    function updateChannelTiles(messages) {
        const previousStructure = channelStructureSignature();

        for (const message of messages) {
            // replace all tiles or remove the reporting peer's tiles before merging updates
            if (message.replaceAll)
                state.channelTiles.clear();
            else if (Number(message.peerId))
                for (const [key, tile] of state.channelTiles)
                    if (Number(tile.peerId) === Number(message.peerId)) state.channelTiles.delete(key);

            // merge incoming channel tiles by peer and unique ID
            for (const tile of message.channels || []) {
                const peer = Number(tile.peerId);
                const unique = Number(tile.uniqueId);
                if (peer > 0 && Number.isFinite(unique)) state.channelTiles.set(`${peer}:${unique}`, tile);
            }
        }

        rebuildChannelStatusIndex();
        refreshChannelNodeState();
        if (detectChannelTrafficChanges())
            schedulePeerActivityRefresh();

        if (previousStructure === channelStructureSignature())
            return;

        clearTimeout(channelLayoutTimer);

        channelLayoutTimer = setTimeout(() => {
            if (!state.snapshot) return;
            state.layoutDataSignature = topologyStructureSignature(state.snapshot);
            layout(state.snapshot, false);
        }, 120);
    }

    /** Coalesce the high-rate per-peer SysView feed into bounded UI updates. */
    function queueChannelTiles(message) {
        if (message.replaceAll) {
            pendingChannelSnapshot = message;
            pendingChannelUpdates.clear();
        } else {
            const peerId = Number(message.peerId);
            if (peerId > 0)
                pendingChannelUpdates.set(peerId, message);
        }

        if (channelUpdateTimer !== null)
            return;

        channelUpdateTimer = setTimeout(() => {
            channelUpdateTimer = null;
            const messages = [];
            if (pendingChannelSnapshot) {
                messages.push(pendingChannelSnapshot);
                pendingChannelSnapshot = null;
            }
            messages.push(...pendingChannelUpdates.values());
            pendingChannelUpdates.clear();
            if (messages.length)
                updateChannelTiles(messages);
        }, 50);
    }

    /**
     * Connect to the public SysView relay for channel snapshots and call events.
     * The SSE snapshot remains the fallback when this endpoint is unavailable.
     */
    function connectSysView() {
        const protocol = location.protocol === "https:" ? "wss:" : "ws:";
        const ws = new WebSocket(`${protocol}//${location.host}${rootPath}/ws/topology`);

        ws.onopen = () => {
            state.sysViewSocketConnected = true;
            state.sysViewState = "connecting";
            clearTimeout(restFallbackTimer);
            const snapshotAtOpen = state.lastRestSnapshotAt;
            restFallbackTimer = setTimeout(() => {
                if (state.lastRestSnapshotAt === snapshotAtOpen)
                    connectRest();
            }, 4000);
            refreshHeaderStatus();
        };

        // handle incoming SysView messages
        ws.onmessage = (event) => {
            let message;
            try {
                message = JSON.parse(event.data);
            } catch (_) {
                return;
            }

            if (message.type === "topology_state") {
                state.sysViewState = String(message.state || "unknown");
                refreshHeaderStatus();
                return;
            }

            if (message.type === "topology_snapshot") {
                const snapshot = message.snapshot;
                if (snapshot && typeof snapshot === "object") {
                    clearTimeout(restFallbackTimer);
                    state.lastRestSnapshotAt = Number(snapshot.fetchedAt) || Date.now();
                    state.restStreamConnected = true;
                    disconnectRest();
                    queueRestSnapshot(snapshot);
                    refreshHeaderStatus();
                }
                return;
            }

            if (message.type === "topology_snapshot_error") {
                connectRest();
                return;
            }

            // update channel tiles from live SysView snapshots
            if (message.type === "topology_channels") {
                state.sysViewChannelsLive = true;
                queueChannelTiles(message);
                return;
            }

            // The relay collapses its high-rate per-peer feed into 100 ms batches.
            if (message.type === "topology_channel_batch") {
                state.sysViewChannelsLive = true;
                for (const update of message.updates || [])
                    queueChannelTiles(update);
                return;
            }

            // process only call start and end events from SysView
            if (message.type !== "net_event" || !["call_start", "call_end"].includes(String(message.payload?.type))) return;

            const call = message.payload;
            const key = callKey(call);
            const sourcePeer = Number(call.peerId) || state.sourcePeers.get(Number(call.srcId)) || Number(state.calls.get(key)?.peerId);
            const reconciliationKey = `${sourcePeer}:${Number(call.dstId)}`;

            // reconcile SysView call events with REST calls for the same source peer and destination
            if (call.type === "call_start") {
                state.recentCallEnds.delete(reconciliationKey);
                for (const [existingKey, existing] of state.calls)
                    if (existing.source === "rest" && Number(existing.peerId) === sourcePeer && Number(existing.dstId) === Number(call.dstId)) state.calls.delete(existingKey);

                const liveCall = {
                    ...call,
                    peerId: sourcePeer,
                    source: "sysview"
                };
                state.calls.set(key, liveCall);

                runEffects("callStart", liveCall);
            } else {
                const endedCall = state.calls.get(key) || {...call, peerId: sourcePeer, source: "sysview"};
                const routes = callRoutes().filter((route) => callMatchesGrant(route.call, endedCall));
                state.calls.delete(key);

                if (sourcePeer > 0) {
                    for (const [existingKey, existing] of state.calls)
                        if (existing.source === "rest" && Number(existing.peerId) === sourcePeer && Number(existing.dstId) === Number(call.dstId)) state.calls.delete(existingKey);
                    state.recentCallEnds.set(reconciliationKey, performance.now() + 10000);
                }

                runEffects("callEnd", endedCall, routes);
            }
            invalidateTrafficFlows();
            schedulePeerActivityRefresh();
        };

        // reconnect to SysView after the connection closes
        ws.onclose = () => {
            state.sysViewSocketConnected = false;
            state.sysViewState = "disconnected";
            clearTimeout(restFallbackTimer);
            connectRest();
            refreshHeaderStatus();
            setTimeout(connectSysView, 3000);
        };
    }

    // ---------------------------------------------------------------------
    // User interaction
    // ---------------------------------------------------------------------

    /** Select a node and expand/collapse large sites when their hub is clicked. */
    function selectTopologyNode(node) {
        const previousSite = state.expandedSite;
        if (node?.kind === "site")
            state.expandedSite = state.expandedSite === node.id ? null : node.id;
        else if (!node || node.parent !== state.expandedSite)
            state.expandedSite = null;
        const toggleClosed = node?.kind === "site" && previousSite === node.id;

        state.selected = node && node.kind !== "core" && !toggleClosed ? node.id : null;
        if (state.snapshot && previousSite !== state.expandedSite)
            layout(state.snapshot, false);
        else {
            renderPeers();
            requestRender();
        }
    }

    /** Return distance and midpoint information for the first two pointers. */
    function currentPinch() {
        const points = Array.from(activePointers.values()).slice(0, 2);
        if (points.length < 2)
            return null;

        return {
            distance: Math.hypot(points[1].x - points[0].x, points[1].y - points[0].y),
            x: (points[0].x + points[1].x) / 2,
            y: (points[0].y + points[1].y) / 2
        };
    }

    if (touchCapable) {
        app.classList.add("touch-enabled");
        document.getElementById("topology-map-help").textContent = "Pinch to zoom · drag to pan · tap Center to reset";
    }

    canvas.addEventListener("wheel", (event) => {
        event.preventDefault();
        const rect = canvas.getBoundingClientRect();
        zoomAt(event.deltaY < 0 ? 1.14 : .88, event.clientX - rect.left, event.clientY - rect.top);
    }, {
        passive: false
    });

    canvas.addEventListener("pointerdown", (event) => {
        activePointers.set(event.pointerId, {
            x: event.clientX,
            y: event.clientY
        });

        canvas.setPointerCapture(event.pointerId);
        if (activePointers.size >= 2) {
            finishStructuralPan();
            pinchGesture = currentPinch();
            state.dragging = false;
            state.moved = true;
            return;
        }

        state.dragging = true;
        state.moved = false;
        backgroundCanvas.style.willChange = "transform";
        state.pointer = {
            x: event.clientX,
            y: event.clientY
        };
        canvas.style.cursor = "grabbing";
    });

    canvas.addEventListener("pointermove", (event) => {
        if (activePointers.has(event.pointerId)) activePointers.set(event.pointerId, {
            x: event.clientX,
            y: event.clientY
        });

        if (activePointers.size >= 2) {
            const nextPinch = currentPinch();
            if (!nextPinch || !pinchGesture) {
                pinchGesture = nextPinch;
                return;
            }

            const rect = canvas.getBoundingClientRect();
            const factor = pinchGesture.distance > 0 ? nextPinch.distance / pinchGesture.distance : 1;
            zoomAt(factor, nextPinch.x - rect.left, nextPinch.y - rect.top);

            state.camera.x -= (nextPinch.x - pinchGesture.x) / state.camera.zoom;
            state.camera.y -= (nextPinch.y - pinchGesture.y) / state.camera.zoom;
            state.moved = true;
            pinchGesture = nextPinch;
            requestStructuralRender();
            return;
        }

        if (!state.dragging)
            return;

        const dx = event.clientX - state.pointer.x;
        const dy = event.clientY - state.pointer.y;
        if (Math.abs(dx) + Math.abs(dy) > 2)
            state.moved = true;

        state.camera.x -= dx / state.camera.zoom;
        state.camera.y -= dy / state.camera.zoom;
        state.pointer = {
            x: event.clientX,
            y: event.clientY
        };
        previewStructuralPan(dx, dy);
        requestRender();
    });

    // handle pointer release and cancellation
    const finishPointer = (event) => {
        const wasPinching = activePointers.size >= 2 || pinchGesture !== null;
        activePointers.delete(event.pointerId);
        if (canvas.hasPointerCapture(event.pointerId)) canvas.releasePointerCapture(event.pointerId);
        if (activePointers.size === 1 && wasPinching) {
            const remaining = Array.from(activePointers.values())[0];
            state.pointer = remaining;
            state.dragging = true;
            pinchGesture = null;
            return;
        }

        state.dragging = false;
        pinchGesture = null;
        canvas.style.cursor = "grab";
        finishStructuralPan();
        if (state.moved || wasPinching || event.type === "pointercancel") {
            scheduleCameraSave();
            return;
        }

        const rect = canvas.getBoundingClientRect();
        const point = screenToWorld(event.clientX - rect.left, event.clientY - rect.top);
        const hitRadius = 14 / state.camera.zoom;
        const hit = state.nodes.find((node) => Math.hypot(node.x - point.x, node.y - point.y) <= Math.max(node.r, hitRadius));
        selectTopologyNode(hit);
    };

    canvas.addEventListener("pointerup", finishPointer);
    canvas.addEventListener("pointercancel", finishPointer);
    canvas.addEventListener("dblclick", fitNetwork);

    document.getElementById("topology-peer-list").addEventListener("click", (event) => {
        const card = event.target.closest("[data-peer-id]");
        if (!card) return;
        const key = card.dataset.peerId;
        const node = state.byId.get(key) || state.byId.get(Number(key));
        if (!node) return;
        state.camera.x = node.x;
        state.camera.y = node.y;
        state.camera.zoom = Math.max(state.camera.zoom, 1);
        scheduleCameraSave();
        requestStructuralRender();
        selectTopologyNode(node);
    });
    document.getElementById("topology-grants").addEventListener("click", (event) => {
        const button = event.target.closest("[data-grant-key]");
        if (!button) return;
        const grant = state.grants.get(button.dataset.grantKey);
        if (!grant) return;
        state.selectedGrant = state.selectedGrant && grantKey(state.selectedGrant) === button.dataset.grantKey ? null : grant;
        invalidateTrafficFlows();
        renderSnapshot(state.snapshot);
    });
    document.getElementById("topology-filter").addEventListener("input", renderPeers);
    document.getElementById("topology-zoom-in").addEventListener("click", () => zoomAt(1.25, canvas.clientWidth / 2, canvas.clientHeight / 2));
    document.getElementById("topology-zoom-out").addEventListener("click", () => zoomAt(.8, canvas.clientWidth / 2, canvas.clientHeight / 2));
    document.getElementById("topology-fit").addEventListener("click", fitNetwork);
    document.getElementById("topology-animation-mode").addEventListener("click", (event) => {
        const button = event.target.closest("[data-animation-mode]");
        if (button) setAnimationMode(button.dataset.animationMode);
    });

    let viewportResizeTimer = null;

    /** Debounced viewport handler that reapplies the root-focused fit. */
    const refitAfterViewportResize = () => {
        sizeGrantTicker();
        requestStructuralRender();
        if (performance.now() < state.ignoreResizeUntil) return;
        clearTimeout(viewportResizeTimer);
        viewportResizeTimer = setTimeout(() => {
            if (state.snapshot && performance.now() >= state.ignoreResizeUntil) fitNetwork();
        }, 120);
    };

    window.addEventListener("resize", refitAfterViewportResize);

    if (window.visualViewport)
        window.visualViewport.addEventListener("resize", refitAfterViewportResize);

    window.addEventListener("pagehide", persistCamera);

    // Do not treat time spent in a hidden/background tab as animation time.
    // Visible frames otherwise retain real elapsed timing at every zoom level.
    document.addEventListener("visibilitychange", () => {
        state.lastAnimationTimestamp = null;
        fpsWindowStartedAt = null;
        const now = performance.now();
        for (const pulse of state.pulses)
            pulse.lastAt = now;
        for (const reveal of trunkRevealStates.values())
            reveal.lastAt = now;
        if (!document.hidden)
            requestRender();
    });

    canvas.style.cursor = "grab";

    window.SkynetTopology = Object.freeze({
        registerEffect,
        rootPath,
        reducedMotion,
        get fancyAnimations() { return fancyAnimations(); },
        colors: Object.freeze({...colors}),
        get state() { return state; },
        callKey,
        channelActivity,
        channelStatusForNodeId,
        renderableTrafficFlows,
        renderedAttachmentPath,
        curvedPathPoints,
        pointAlong,
        pointAtDistance,
        pathLength,
        drawPolyline,
        renderPeers,
        schedulePeerRender,
        schedulePeerActivityRefresh
    });

    refreshHeaderStatus();
    setInterval(refreshHeaderStatus, 1000);
    connectSysView();
    setAnimationMode(animationMode);
    requestRender();
}());

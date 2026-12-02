/* SPDX-License-Identifier: GPL-2.0-only */
/**
 * Digital Voice Modem - FNE CLI/Web UI Management Platform
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 DVMProject Authors
 *
 */
"use strict";

/** Parse topology SSE payloads without blocking the topology render thread. */
self.onmessage = (event) => {
    try {
        self.postMessage({snapshot: JSON.parse(String(event.data))});
    } catch (_) {
        self.postMessage({error: true});
    }
};

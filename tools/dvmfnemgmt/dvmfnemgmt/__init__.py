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
DVM FNE CLI/Web UI Management Platform
"""

__version__ = "1.0.0"
__author__ = "DVMProject Authors"
__license__ = "GPL-2.0-only"

from dvmfnemgmt.core.config import ConsoleConfig
from dvmfnemgmt.core.api_client import DVMAPIClient

__all__ = [
    "ConsoleConfig",
    "DVMAPIClient",
    "__version__",
]

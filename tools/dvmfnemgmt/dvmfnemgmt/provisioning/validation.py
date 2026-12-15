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
"""Frequency band plans and channel assignment validation."""

from typing import Dict, Optional, Tuple


BAND_PRESETS: Dict[str, Dict[str, float]] = {
    "800mhz": {"channel_id": 0, "base_hz": 851006250, "spacing_khz": 6.25,
               "offset_mhz": -45.0, "bandwidth_khz": 12.5, "min_mhz": 851.0, "max_mhz": 870.0},
    "900mhz": {"channel_id": 15, "base_hz": 935001250, "spacing_khz": 6.25,
               "offset_mhz": -39.0, "bandwidth_khz": 12.5, "min_mhz": 935.0, "max_mhz": 960.0},
    "uhf": {"channel_id": 2, "base_hz": 450000000, "spacing_khz": 6.25,
            "offset_mhz": 5.0, "bandwidth_khz": 12.5, "min_mhz": 450.0, "max_mhz": 470.0},
    "vhf": {"channel_id": 3, "base_hz": 146000000, "spacing_khz": 6.25,
            "offset_mhz": 0.6, "bandwidth_khz": 12.5, "min_mhz": 146.0, "max_mhz": 148.0},
    "vhf-hi": {"channel_id": 4, "base_hz": 150000000, "spacing_khz": 6.25,
               "offset_mhz": 0.6, "bandwidth_khz": 12.5, "min_mhz": 150.0, "max_mhz": 174.0},
    "uhf-ham": {"channel_id": 5, "base_hz": 430000000, "spacing_khz": 6.25,
                "offset_mhz": 5.0, "bandwidth_khz": 12.5, "min_mhz": 430.0, "max_mhz": 450.0},
}


def calculate_channel_assignment(band_name: str, tx_frequency: int) -> Tuple[int, int, int]:
    """Return channel ID, channel number, and RX frequency for a band and TX frequency."""
    band = BAND_PRESETS[band_name]
    tx_mhz = tx_frequency / 1000000.0
    if not band["min_mhz"] <= tx_mhz <= band["max_mhz"]:
        raise ValueError(
            f"TX frequency must be between {band['min_mhz']:.1f} and {band['max_mhz']:.1f} MHz"
        )
    delta = tx_frequency - int(band["base_hz"])
    spacing_hz = int(band["spacing_khz"] * 1000.0)
    if delta < 0 or delta % spacing_hz:
        raise ValueError(f"TX frequency must align to the {band['spacing_khz']:.2f} kHz channel grid")
    channel_no = delta // spacing_hz
    if channel_no > 4095:
        raise ValueError("calculated channel number exceeds 4095")
    rx_frequency = tx_frequency + int(band["offset_mhz"] * 1000000.0)
    return int(band["channel_id"]), channel_no, rx_frequency


def format_iden_table_entry(band_name: str, channel_id: Optional[int] = None) -> str:
    """Return one ``iden_table.dat`` entry for a configured band preset."""
    band = BAND_PRESETS[band_name]
    resolved_channel_id = int(band["channel_id"]) if channel_id is None else channel_id
    return (
        f"{resolved_channel_id},{int(band['base_hz'])},{band['spacing_khz']:.2f},"
        f"{band['offset_mhz']:.5f},{band['bandwidth_khz']:.1f},"
    )

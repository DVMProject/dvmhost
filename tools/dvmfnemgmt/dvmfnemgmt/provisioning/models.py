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
"""Typed inputs for starter provisioning configuration generation."""

from typing import List, Literal

from pydantic import BaseModel, Field, root_validator, validator

from .validation import calculate_channel_assignment


class ConnectionSettings(BaseModel):
    """Common peer-to-FNE connection settings."""

    peer_id: int = Field(ge=1, le=999999999)
    identity: str = Field(min_length=1, max_length=32)
    fne_address: str = Field(min_length=1, max_length=255)
    fne_port: int = Field(default=62031, ge=1, le=65535)
    fne_password: str = Field(min_length=1, max_length=128)

    @validator("identity", "fne_address", "fne_password")
    def strip_required_text(cls, value: str) -> str:
        value = value.strip()
        if not value:
            raise ValueError("must not be blank")
        return value


class ProtocolSettings(BaseModel):
    """Protocol selection and shared network identifiers."""

    dmr: bool = False
    p25: bool = True
    nxdn: bool = False
    dmr_color_code: int = Field(default=1, ge=0, le=15)
    dmr_net_id: int = Field(default=1, ge=1, le=511)
    dmr_site_model: Literal["tiny", "small", "large", "huge"] = "small"
    p25_nac: int = Field(default=0x293, ge=0, le=0xFFF)
    p25_net_id: int = Field(default=0xBB800, ge=1, le=0xFFFFF)
    p25_sys_id: int = Field(default=1, ge=1, le=0xFFF)
    rfss_id: int = Field(default=1, ge=1, le=255)
    site_id: int = Field(default=1, ge=1, le=1023)
    nxdn_ran: int = Field(default=1, ge=0, le=63)
    nxdn_sys_id: int = Field(default=1, ge=1, le=0xFFFF)
    nxdn_site_id: int = Field(default=1, ge=1, le=0xFFFF)
    dmr_ignore_affiliation_check: bool = False
    dmr_conv_net_grant_demand: bool = False
    p25_hide_remote_grant_log: bool = True
    p25_ignore_affiliation_check: bool = False
    p25_allow_rf_grant_tg_steering: bool = False
    p25_conv_net_grant_demand: bool = False
    nxdn_ignore_affiliation_check: bool = False

    @root_validator
    def require_protocol(cls, values):
        if not any(values.get(name) for name in ("dmr", "p25", "nxdn")):
            raise ValueError("at least one protocol must be enabled")
        limits = {
            "tiny": (511, 7), "small": (127, 31), "large": (31, 127), "huge": (3, 1023),
        }
        model = values.get("dmr_site_model", "small")
        net_max, site_max = limits[model]
        if values.get("dmr") and values.get("dmr_net_id", 1) > net_max:
            raise ValueError(f"DMR Network ID exceeds the {model} site-model maximum of {net_max}")
        if values.get("dmr") and values.get("site_id", 1) > site_max:
            raise ValueError(f"DMR Site ID exceeds the {model} site-model maximum of {site_max}")
        return values


class RpcSettings(BaseModel):
    """RPC listener settings shared across generated host instances."""

    address: str = Field(default="127.0.0.1", min_length=1, max_length=255)
    base_port: int = Field(default=9890, ge=1, le=65535)
    password: str = Field(min_length=1, max_length=128)


class LoggingSettings(BaseModel):
    """Logging settings shared by DVMHost and DVMBridge."""

    display_level: int = Field(default=1, ge=0, le=5)
    file_level: int = Field(default=1, ge=0, le=5)
    file_path: str = "."
    activity_file_path: str = "."
    file_root: str = Field(default="DVM", min_length=1, max_length=64)
    use_syslog: bool = True
    disable_non_authoritative: bool = False


class NetworkBehaviorSettings(BaseModel):
    """Lookup and FNE transfer behavior."""

    update_lookups: bool = True
    save_lookups: bool = False
    allow_activity_transfer: bool = True
    allow_diagnostic_transfer: bool = False
    allow_status_transfer: bool = True


class NetworkSecuritySettings(BaseModel):
    """FNE endpoint encryption and peer key-request settings."""

    encrypted: bool = False
    preshared_key: str = "000102030405060708090A0B0C0D0E0F000102030405060708090A0B0C0D0E0F"
    kmf_preshared_key: str = "000102030405060708090A0B0C0D0E0F000102030405060708090A0B0C0D0E0F"


class LookupSettings(BaseModel):
    """Radio-ID and talkgroup lookup settings."""

    radio_id_file: str = "rid_acl.dat"
    radio_id_time: int = Field(default=0, ge=0)
    radio_id_acl: bool = False
    talkgroup_id_file: str = "talkgroup_rules.yml"
    talkgroup_id_time: int = Field(default=0, ge=0)
    talkgroup_id_acl: bool = False


class RestSettings(BaseModel):
    """REST API settings for generated DVMHost instances."""

    enabled: bool = False
    address: str = "127.0.0.1"
    base_port: int = Field(default=8080, ge=1, le=65535)
    password: str = Field(default="CHANGE-ME", min_length=1, max_length=128)


class SiteSettings(BaseModel):
    """DVMHost site and CW identification settings."""

    latitude: float = Field(default=0.0, ge=-90.0, le=90.0)
    longitude: float = Field(default=0.0, ge=-180.0, le=180.0)
    height: int = Field(default=1, ge=0)
    power: int = Field(default=0, ge=0)
    location: str = Field(default="Anywhere", max_length=128)
    cw_enabled: bool = True
    cw_interval: int = Field(default=10, ge=0)
    cw_callsign: str = Field(default="MYCALL", min_length=1, max_length=8)


class HostBehaviorSettings(BaseModel):
    """Conventional DVMHost mode and talkgroup hang timers."""

    rf_talkgroup_hang: int = Field(default=10, ge=0)
    mode_hang: int = Field(default=10, ge=0)
    rf_mode_hang: int = Field(default=10, ge=0)
    net_mode_hang: int = Field(default=10, ge=0)


class ChannelSettings(BaseModel):
    """RF channel and modem settings."""

    name: str = Field(default="channel", min_length=1, max_length=32)
    frequency_band: Literal["800mhz", "900mhz", "uhf", "vhf", "vhf-hi", "uhf-ham"] = "uhf"
    channel_id: int = Field(default=2, ge=0, le=15)
    channel_no: int = Field(default=0, ge=0, le=4095)
    tx_frequency: int = Field(default=450000000, ge=1, le=1000000000)
    rx_frequency: int = Field(default=455000000, ge=1, le=1000000000)
    modem_type: Literal["uart", "null"] = "uart"
    modem_mode: Literal["air", "dfsi"] = "air"
    modem_port: str = Field(default="/dev/ttyUSB0", max_length=255)
    rx_level: int = Field(default=50, ge=0, le=100)
    tx_level: int = Field(default=50, ge=0, le=100)
    dfsi_rtrt: bool = True
    dfsi_jitter: int = Field(default=200, ge=0)
    dfsi_call_timeout: int = Field(default=200, ge=0)
    dfsi_full_duplex: bool = False

    @root_validator
    def calculate_channel_fields(cls, values):
        band = values.get("frequency_band")
        tx_frequency = values.get("tx_frequency")
        if band and tx_frequency:
            channel_id, channel_no, rx_frequency = calculate_channel_assignment(band, tx_frequency)
            values["channel_id"] = channel_id
            values["channel_no"] = channel_no
            values["rx_frequency"] = rx_frequency
        return values


class BridgeSettings(BaseModel):
    """DVMBridge audio and signaling settings."""

    tx_mode: Literal["dmr", "p25", "analog", "nxdn"] = "p25"
    source_id: int = Field(default=1, ge=1, le=16777215)
    destination_id: int = Field(default=1, ge=1, le=16777215)
    slot: int = Field(default=1, ge=1, le=2)
    local_audio: bool = True
    udp_audio: bool = False
    udp_metadata: bool = False
    udp_send_address: str = "127.0.0.1"
    udp_send_port: int = Field(default=34001, ge=1, le=65535)
    udp_receive_address: str = "127.0.0.1"
    udp_receive_port: int = Field(default=32001, ge=1, le=65535)
    udp_rtp_frames: bool = True
    udp_use_ulaw: bool = False
    vox_sample_level: float = Field(default=80.0, ge=0.0)
    drop_time_ms: int = Field(default=180, ge=0, le=60000)
    rts_ptt_enable: bool = False
    rts_ptt_port: str = "/dev/ttyUSB0"
    cts_cor_enable: bool = False
    cts_cor_port: str = "/dev/ttyUSB0"
    grant_demand: bool = False
    duplicate_to_analog: bool = False
    rx_audio_gain: float = Field(default=1.0, ge=0.0)
    tx_audio_gain: float = Field(default=1.0, ge=0.0)
    vocoder_decoder_gain: float = Field(default=3.0, ge=0.0)
    vocoder_encoder_gain: float = Field(default=3.0, ge=0.0)
    vocoder_auto_gain: bool = False
    detect_mdc1200: bool = False
    override_source_from_mdc: bool = False
    override_source_from_udp: bool = False
    reset_call_for_source_change: bool = False
    preamble_leader_tone: bool = False
    preamble_tone: int = Field(default=2175, ge=1)
    preamble_length: int = Field(default=200, ge=0)
    udp_ignore_rtp_timing: bool = False
    udp_continuous_sequence: bool = False
    udp_usrp: bool = False
    udp_frame_timing: bool = False
    rts_ptt_holdoff_ms: int = Field(default=250, ge=0)
    cts_cor_invert: bool = False
    cts_cor_holdoff_ms: int = Field(default=250, ge=0)
    packet_dump: bool = False
    trace: bool = False
    debug: bool = False
    tek_enabled: bool = False
    tek_algorithm: Literal["aes", "arc4"] = "aes"
    tek_key_id: int = Field(default=1, ge=0, le=65535)

    @root_validator
    def require_audio_transport(cls, values):
        if not values.get("local_audio") and not values.get("udp_audio"):
            raise ValueError("local audio or UDP audio must be enabled")
        if values.get("udp_rtp_frames") and values.get("udp_frame_timing"):
            raise ValueError("RTP framing and bridge-managed UDP frame timing are mutually exclusive")
        if values.get("udp_use_ulaw") and not values.get("udp_rtp_frames"):
            raise ValueError("G.711 u-law requires RTP framing")
        return values


class ProvisioningRequest(BaseModel):
    """Complete request submitted by the web provisioning wizard."""

    configuration_type: Literal["single", "trunked", "bridge"]
    single_template: Literal["conventional", "enhanced"] = "enhanced"
    trunking_protocol: Literal["dmr", "p25"] = "p25"
    connection: ConnectionSettings
    voice_connections: List[ConnectionSettings] = Field(default_factory=list, max_items=32)
    rpc: RpcSettings
    rest: RestSettings = Field(default_factory=RestSettings)
    logging: LoggingSettings = Field(default_factory=LoggingSettings)
    network_behavior: NetworkBehaviorSettings = Field(default_factory=NetworkBehaviorSettings)
    network_security: NetworkSecuritySettings = Field(default_factory=NetworkSecuritySettings)
    lookups: LookupSettings = Field(default_factory=LookupSettings)
    site: SiteSettings = Field(default_factory=SiteSettings)
    host_behavior: HostBehaviorSettings = Field(default_factory=HostBehaviorSettings)
    protocols: ProtocolSettings = Field(default_factory=ProtocolSettings)
    channel: ChannelSettings = Field(default_factory=ChannelSettings)
    voice_channels: List[ChannelSettings] = Field(default_factory=list, max_items=32)
    bridge: BridgeSettings = Field(default_factory=BridgeSettings)

    @root_validator
    def validate_configuration_type(cls, values):
        configuration_type = values.get("configuration_type")
        protocols = values.get("protocols")
        primary_channel = values.get("channel")
        voice_channels = values.get("voice_channels") or []
        uses_dfsi = (
            configuration_type != "bridge"
            and (
                (primary_channel and primary_channel.modem_mode == "dfsi")
                or any(channel.modem_mode == "dfsi" for channel in voice_channels)
            )
        )
        if uses_dfsi:
            p25_only = protocols and protocols.p25 and not protocols.dmr and not protocols.nxdn
            if not p25_only or (
                configuration_type == "trunked" and values.get("trunking_protocol") != "p25"
            ):
                raise ValueError("DFSI modem mode requires P25 as the only enabled protocol")
        if configuration_type == "trunked" and not values.get("voice_channels"):
            raise ValueError("a trunked system requires at least one voice channel")
        if configuration_type == "trunked":
            channels = values.get("voice_channels") or []
            connections = values.get("voice_connections") or []
            if len(channels) != len(connections):
                raise ValueError("each trunked voice channel requires a selected peer")
            peer_ids = [values.get("connection").peer_id] if values.get("connection") else []
            peer_ids.extend(connection.peer_id for connection in connections)
            if len(peer_ids) != len(set(peer_ids)):
                raise ValueError("control and voice channels must use distinct peer IDs")
            highest_rpc_port = values.get("rpc").base_port + len(channels) if values.get("rpc") else 0
            if highest_rpc_port > 65535:
                raise ValueError("RPC port range exceeds 65535")
            rest = values.get("rest")
            if rest and rest.enabled and rest.base_port + len(channels) > 65535:
                raise ValueError("REST port range exceeds 65535")
        return values

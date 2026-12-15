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
"""Generate downloadable starter configurations without filesystem writes."""

import io
import re
import zipfile
from collections.abc import MutableMapping
from dataclasses import dataclass
from importlib import resources
from typing import Any, Dict, List

from ruamel.yaml import YAML
from ruamel.yaml.comments import CommentedMap
from ruamel.yaml.scalarint import ScalarInt
from ruamel.yaml.scalarstring import PlainScalarString

from .models import ChannelSettings, ProvisioningRequest
from .validation import BAND_PRESETS, format_iden_table_entry


@dataclass(frozen=True)
class GeneratedFile:
    """One generated download artifact."""

    filename: str
    content: bytes


@dataclass(frozen=True)
class GeneratedBundle:
    """Generated artifacts and non-fatal review warnings."""

    suggested_name: str
    files: List[GeneratedFile]
    warnings: List[str]

    def download(self):
        """Return the final filename, media type, and bytes."""
        if len(self.files) == 1:
            item = self.files[0]
            return item.filename, "application/yaml", item.content
        output = io.BytesIO()
        with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED) as archive:
            for item in self.files:
                archive.writestr(item.filename, item.content)
        return self.suggested_name, "application/zip", output.getvalue()


_REQUIRED_TEMPLATE_PATHS = {
    "config.example.yml": (
        "log", "network", "system.info", "system.config", "system.config.controlCh",
        "system.cwId",
        "system.modem", "system.modem.protocol", "system.modem.protocol.uart",
        "system.modem.dfsi", "system.radio_id", "system.talkgroup_id",
        "protocols.dmr", "protocols.dmr.control", "protocols.p25",
        "protocols.p25.control", "protocols.nxdn", "protocols.nxdn.control",
    ),
    "bridge-config.example.yml": ("log", "network", "system", "system.tek"),
}


def _require_mapping(config: Any, template_name: str, dotted_path: str) -> None:
    """Require one generator-owned mapping path in a vendored example template."""
    value = config
    for part in dotted_path.split("."):
        if not isinstance(value, MutableMapping) or part not in value:
            raise RuntimeError(
                f"Provisioning template {template_name!r} is incompatible: "
                f"required mapping {dotted_path!r} is missing"
            )
        value = value[part]
    if not isinstance(value, MutableMapping):
        raise RuntimeError(
            f"Provisioning template {template_name!r} is incompatible: "
            f"required path {dotted_path!r} is not a mapping"
        )


def _load_template(name: str) -> Any:
    template = resources.read_text("dvmfnemgmt.provisioning.templates", name)
    yaml = YAML(typ="rt")
    yaml.preserve_quotes = True
    config = yaml.load(template)
    for path in _REQUIRED_TEMPLATE_PATHS[name]:
        _require_mapping(config, name, path)
    if name == "config.example.yml":
        if "iAgreeNotToBeStupid" not in config:
            raise RuntimeError(
                "Provisioning template 'config.example.yml' is incompatible: "
                "required key 'iAgreeNotToBeStupid' is missing"
            )
        if not isinstance(config["system"]["config"].get("voiceChNo"), list):
            raise RuntimeError(
                "Provisioning template 'config.example.yml' is incompatible: "
                "required list 'system.config.voiceChNo' is missing"
            )
    return config


def _yaml_file(filename: str, config: Any, template_name: str) -> GeneratedFile:
    header = (
        "# DVM Starter Provisioning Configuration\n"
        f"# Template: {template_name}; revision: 1\n"
        "# Review and complete this configuration before deployment.\n\n"
    )
    yaml = YAML(typ="rt")
    yaml.preserve_quotes = True
    yaml.indent(mapping=4, sequence=4, offset=2)
    output = io.StringIO()
    yaml.dump(config, output)
    text = header + output.getvalue()
    return GeneratedFile(filename, text.encode("utf-8"))


def _safe_name(value: str) -> str:
    return re.sub(r"[^a-z0-9_-]+", "-", value.lower()).strip("-") or "peer"


def _hex_scalar(value: int, width: int) -> Any:
    """Return an unquoted, fixed-width hexadecimal YAML scalar."""
    text = f"{value:0{width}X}"
    if text.isdigit():
        return ScalarInt(int(text), width=width)
    return PlainScalarString(text)


def _apply_connection(config: Any, request: ProvisioningRequest, connection=None, rpc_offset: int = 0) -> None:
    conn = connection or request.connection
    # Generated host configurations explicitly acknowledge the required runtime guard.
    config["iAgreeNotToBeStupid"] = True
    config["network"].update({
        "id": conn.peer_id,
        "address": conn.fne_address,
        "port": conn.fne_port,
        "password": conn.fne_password,
        "rpcAddress": request.rpc.address,
        "rpcPort": request.rpc.base_port + rpc_offset,
        "rpcPassword": request.rpc.password,
        "restEnable": request.rest.enabled,
        "restAddress": request.rest.address,
        "restPort": request.rest.base_port + rpc_offset,
        "restPassword": request.rest.password,
        "updateLookups": request.network_behavior.update_lookups,
        "saveLookups": request.network_behavior.save_lookups,
        "allowActivityTransfer": request.network_behavior.allow_activity_transfer,
        "allowDiagnosticTransfer": request.network_behavior.allow_diagnostic_transfer,
        "allowStatusTransfer": request.network_behavior.allow_status_transfer,
        "encrypted": request.network_security.encrypted,
        "presharedKey": request.network_security.preshared_key,
        "kmfPresharedKey": request.network_security.kmf_preshared_key,
    })
    config["system"]["identity"] = conn.identity
    logging = request.logging
    config["log"].update({
        "displayLevel": logging.display_level, "fileLevel": logging.file_level,
        "filePath": logging.file_path, "activityFilePath": logging.activity_file_path,
        "fileRoot": logging.file_root, "useSyslog": logging.use_syslog,
        "disableNonAuthoritiveLogging": logging.disable_non_authoritative,
    })
    lookups = request.lookups
    config["system"]["radio_id"].update({
        "file": lookups.radio_id_file, "time": 0 if request.network_behavior.update_lookups else lookups.radio_id_time,
        "acl": lookups.radio_id_acl,
    })
    config["system"]["talkgroup_id"].update({
        "file": lookups.talkgroup_id_file, "time": 0 if request.network_behavior.update_lookups else lookups.talkgroup_id_time,
        "acl": lookups.talkgroup_id_acl,
    })
    site = request.site
    config["system"]["info"].update({
        "latitude": site.latitude, "longitude": site.longitude, "height": site.height,
        "power": site.power, "location": site.location,
    })
    config["system"]["cwId"].update({
        "enable": site.cw_enabled, "time": site.cw_interval, "callsign": site.cw_callsign,
    })


def _apply_protocols(config: Any, request: ProvisioningRequest) -> None:
    protocols = request.protocols
    for name in ("dmr", "p25", "nxdn"):
        config["protocols"][name]["enable"] = getattr(protocols, name)
    system = config["system"]["config"]
    system.update({
        "colorCode": protocols.dmr_color_code,
        "dmrNetId": protocols.dmr_net_id,
        "nac": _hex_scalar(protocols.p25_nac, 3),
        "netId": _hex_scalar(protocols.p25_net_id, 5),
        "sysId": _hex_scalar(protocols.p25_sys_id, 3),
        "rfssId": protocols.rfss_id,
        "siteId": _hex_scalar(protocols.site_id, 1) if protocols.p25 else protocols.site_id,
        "ran": protocols.nxdn_ran,
    })
    if protocols.nxdn and not protocols.p25:
        system["sysId"] = protocols.nxdn_sys_id
    if protocols.nxdn and not protocols.p25 and not protocols.dmr:
        system["siteId"] = protocols.nxdn_site_id


def _apply_channel(config: Any, channel: ChannelSettings) -> None:
    system = config["system"]
    system_config = system["config"]
    system_config.update({
        "channelId": channel.channel_id,
        "channelNo": _hex_scalar(channel.channel_no, 3),
    })
    protocol = system["modem"]["protocol"]
    protocol["type"] = channel.modem_type
    protocol["mode"] = channel.modem_mode
    if channel.modem_type == "uart":
        protocol["uart"].update({"port": channel.modem_port, "speed": 115200})
    system["modem"].update({
        "rxLevel": channel.rx_level, "txLevel": channel.tx_level,
    })
    system["modem"]["dfsi"].update({
        "rtrt": channel.dfsi_rtrt, "jitter": channel.dfsi_jitter,
        "callTimeout": channel.dfsi_call_timeout,
        "fullDuplex": channel.dfsi_full_duplex,
    })


def _set_voice_channel_refs(config: Any, references: List[Dict[str, Any]]) -> None:
    """Replace the example voice-channel entries without retaining stale comments."""
    system_config = config["system"]["config"]
    sequence = system_config["voiceChNo"]
    # The example's first-item comments are attached both to the mapping key and
    # the sequence. Keeping those tokens after replacing the sample can make
    # ruamel emit an invalid, unindented sequence (and corrupt a later mapping).
    key_comment = system_config.ca.items.get("voiceChNo")
    if key_comment is not None:
        key_comment[3] = None
    sequence.ca.comment = None
    sequence.clear()
    if not references:
        sequence.fa.set_flow_style()
        return
    sequence.fa.set_block_style()
    comments = {
        "channelId": "Channel identity corresponding to iden_table.dat.",
        "channelNo": "Transmit channel number calculated from the identity table.",
        "rpcAddress": "RPC address of the voice-channel host.",
        "rpcPort": "RPC port of the voice-channel host.",
        "rpcPassword": "RPC access password of the voice-channel host.",
    }
    for reference in references:
        item = CommentedMap(reference)
        for key, comment in comments.items():
            item.yaml_set_comment_before_after_key(key, before=comment)
        sequence.append(item)


def _single(request: ProvisioningRequest) -> GeneratedBundle:
    config = _load_template("config.example.yml")
    _apply_connection(config, request)
    _apply_protocols(config, request)
    _apply_channel(config, request.channel)
    behavior = request.host_behavior
    enabled_protocol_count = sum(
        bool(getattr(request.protocols, name)) for name in ("dmr", "p25", "nxdn")
    )
    config["system"].update({
        "rfTalkgroupHang": behavior.rf_talkgroup_hang,
        "modeHang": behavior.mode_hang,
        "fixedMode": enabled_protocol_count == 1,
    })
    # rfModeHang and netModeHang are optional overrides in the example. Keep
    # them absent at the documented value so generated files retain that shape.
    system = config["system"]
    insert_position = list(system).index("modeHang") + 1
    for key, value, comment in (
        ("rfModeHang", behavior.rf_mode_hang,
         "Amount of time the host will hang on an RF-received digital mode. (seconds)"),
        ("netModeHang", behavior.net_mode_hang,
         "Amount of time the host will hang on a network-received digital mode. (seconds)"),
    ):
        if value == 10:
            system.pop(key, None)
        else:
            if key in system:
                system[key] = value
            else:
                system.insert(insert_position, key, value)
                system.yaml_set_comment_before_after_key(key, before=comment)
            insert_position = list(system).index(key) + 1
    protocols = request.protocols
    config["protocols"]["dmr"].update({
        "ignoreAffiliationCheck": protocols.dmr_ignore_affiliation_check,
        "convNetGrantDemand": protocols.dmr_conv_net_grant_demand,
    })
    config["protocols"]["p25"].update({
        "hideRemoteGrantLog": protocols.p25_hide_remote_grant_log,
        "ignoreAffiliationCheck": protocols.p25_ignore_affiliation_check,
        "convNetGrantDemand": protocols.p25_conv_net_grant_demand,
    })
    config["protocols"]["p25"]["control"]["allowRFGrantTGSteering"] = (
        protocols.p25_allow_rf_grant_tg_steering
    )
    config["protocols"]["nxdn"]["ignoreAffiliationCheck"] = (
        protocols.nxdn_ignore_affiliation_check
    )
    # The example contains a sample trunking voice-channel reference. It must
    # not leak into a conventional or enhanced single-host configuration.
    _set_voice_channel_refs(config, [])
    enhanced = request.single_template == "enhanced"
    for name in ("dmr", "p25"):
        config["protocols"][name]["control"].update({
            "enable": enhanced and getattr(request.protocols, name),
            "dedicated": False,
        })
    config_filename = f"{_safe_name(request.connection.identity)}.yml"
    files = [
        _yaml_file(config_filename, config, request.single_template),
        _iden_file([request.channel]),
    ]
    filename = f"{_safe_name(request.connection.identity)}-starter.zip"
    return GeneratedBundle(filename, files, [])


def _iden_file(channels: List[ChannelSettings]) -> GeneratedFile:
    """Create the dvmhost identity-table artifact for the supplied RF channels."""
    unique_channels = {channel.channel_id: channel for channel in channels}
    lines = [
        "# Identity Table - Frequency Bandplan",
        "# ChId,Base Freq (Hz),Spacing (kHz),Input Offset (MHz),Bandwidth (kHz),",
    ]
    for channel in unique_channels.values():
        lines.append(format_iden_table_entry(channel.frequency_band, channel.channel_id))
    return GeneratedFile("iden_table.dat", ("\n".join(lines) + "\n").encode("utf-8"))


def _trunked(request: ProvisioningRequest) -> GeneratedBundle:
    files = []
    channels = [("cc", request.channel, request.connection)] + [
        (f"vc{index}", channel, request.voice_connections[index - 1])
        for index, channel in enumerate(request.voice_channels, 1)
    ]
    voice_channel_refs = [
        {
            "channelId": channel.channel_id,
            "channelNo": _hex_scalar(channel.channel_no, 3),
            "rpcAddress": request.rpc.address,
            "rpcPort": request.rpc.base_port + index,
            "rpcPassword": request.rpc.password,
        }
        for index, channel in enumerate(request.voice_channels, 1)
    ]
    for index, (role, channel, connection) in enumerate(channels):
        config = _load_template("config.example.yml")
        _apply_connection(config, request, connection, index)
        _apply_protocols(config, request)
        _apply_channel(config, channel)
        config["system"]["fixedMode"] = True
        config["system"]["config"].update({
            "authoritative": role == "cc",
            "supervisor": role == "cc",
        })
        if role == "cc":
            _set_voice_channel_refs(config, voice_channel_refs)
            config["system"]["config"]["controlCh"].update({
                "rpcAddress": request.rpc.address,
                "rpcPort": 0,
                "rpcPassword": request.rpc.password,
                "notifyEnable": True,
            })
        else:
            _set_voice_channel_refs(config, [])
            config["system"]["config"]["controlCh"].update({
                "rpcAddress": request.rpc.address,
                "rpcPort": request.rpc.base_port,
                "rpcPassword": request.rpc.password,
                "notifyEnable": True,
            })
        for name in ("dmr", "p25", "nxdn"):
            enabled = name == request.trunking_protocol
            config["protocols"][name]["enable"] = enabled
            config["protocols"][name]["control"].update({
                "enable": enabled and role == "cc",
                "dedicated": enabled and role == "cc",
            })
        files.append(_yaml_file(f"{role}.yml", config, f"trunked-{role}"))

    files.append(_iden_file([channel for _, channel, _ in channels]))
    name = f"{_safe_name(request.connection.identity)}-trunked.zip"
    return GeneratedBundle(name, files, [])


def _bridge(request: ProvisioningRequest) -> GeneratedBundle:
    config = _load_template("bridge-config.example.yml")
    conn = request.connection
    bridge = request.bridge
    security = request.network_security
    config["network"].update({
        "id": conn.peer_id, "address": conn.fne_address, "port": conn.fne_port,
        "password": conn.fne_password, "sourceId": bridge.source_id,
        "destinationId": bridge.destination_id, "slot": bridge.slot,
        "encrypted": security.encrypted, "presharedKey": security.preshared_key,
        "kmfPresharedKey": security.kmf_preshared_key,
        "allowDiagnosticTransfer": request.network_behavior.allow_diagnostic_transfer,
        "packetDump": bridge.packet_dump, "debug": bridge.debug,
        "overrideSourceIdFromMDC": bridge.override_source_from_mdc,
        "overrideSourceIdFromUDP": bridge.override_source_from_udp,
        "resetCallForSourceIdChange": bridge.reset_call_for_source_change,
    })
    logging = request.logging
    config["log"].update({
        "displayLevel": logging.display_level, "fileLevel": logging.file_level,
        "filePath": logging.file_path, "activityFilePath": logging.activity_file_path,
        "fileRoot": logging.file_root, "useSyslog": logging.use_syslog,
    })
    system = config["system"]
    system.update({
        "identity": conn.identity,
        "netId": f"{request.protocols.p25_net_id:05X}",
        "sysId": f"{request.protocols.p25_sys_id:03X}",
        "txMode": {"dmr": 1, "p25": 2, "analog": 3, "nxdn": 4}[bridge.tx_mode],
        "localAudio": bridge.local_audio, "udpAudio": bridge.udp_audio,
        "udpMetadata": bridge.udp_metadata, "udpSendAddress": bridge.udp_send_address,
        "udpSendPort": bridge.udp_send_port, "udpReceiveAddress": bridge.udp_receive_address,
        "udpReceivePort": bridge.udp_receive_port, "udpRTPFrames": bridge.udp_rtp_frames,
        "udpUseULaw": bridge.udp_use_ulaw, "voxSampleLevel": bridge.vox_sample_level,
        "dropTimeMs": bridge.drop_time_ms, "rtsPttEnable": bridge.rts_ptt_enable,
        "rtsPttPort": bridge.rts_ptt_port, "ctsCorEnable": bridge.cts_cor_enable,
        "ctsCorPort": bridge.cts_cor_port,
        "grantDemand": bridge.grant_demand, "duplicateToAnalog": bridge.duplicate_to_analog,
        "rxAudioGain": bridge.rx_audio_gain, "txAudioGain": bridge.tx_audio_gain,
        "vocoderDecoderAudioGain": bridge.vocoder_decoder_gain,
        "vocoderEncoderAudioGain": bridge.vocoder_encoder_gain,
        "vocoderDecoderAutoGain": bridge.vocoder_auto_gain,
        "detectAnalogMDC1200": bridge.detect_mdc1200,
        "preambleLeaderTone": bridge.preamble_leader_tone,
        "preambleTone": bridge.preamble_tone, "preambleLength": bridge.preamble_length,
        "udpIgnoreRTPTiming": bridge.udp_ignore_rtp_timing,
        "udpRTPContinuousSeq": bridge.udp_continuous_sequence,
        "udpUsrp": bridge.udp_usrp, "udpFrameTiming": bridge.udp_frame_timing,
        "rtsPttHoldoffMs": bridge.rts_ptt_holdoff_ms,
        "ctsCorInvert": bridge.cts_cor_invert, "ctsCorHoldoffMs": bridge.cts_cor_holdoff_ms,
        "trace": bridge.trace, "debug": bridge.debug,
    })
    system["tek"].update({
        "enable": bridge.tek_enabled,
        "tekAlgo": bridge.tek_algorithm,
        "tekKeyId": bridge.tek_key_id,
    })
    filename = f"{_safe_name(conn.identity)}-bridge.yml"
    return GeneratedBundle(filename, [_yaml_file(filename, config, "dvmbridge")], [])


def generate_bundle(request: ProvisioningRequest) -> GeneratedBundle:
    """Generate the requested starter configuration bundle."""
    if request.configuration_type == "single":
        return _single(request)
    if request.configuration_type == "trunked":
        return _trunked(request)
    return _bridge(request)


def _channel_summary(label: str, channel: ChannelSettings) -> Dict:
    """Build display values for one resolved channel assignment."""
    band = BAND_PRESETS[channel.frequency_band]
    return {
        "title": label,
        "items": [
            {"label": "Channel name", "value": channel.name},
            {"label": "Frequency band", "value": channel.frequency_band},
            {"label": "Channel ID", "value": str(channel.channel_id)},
            {"label": "Channel number (hex)", "value": f"{channel.channel_no:03X}"},
            {"label": "TX frequency", "value": f"{channel.tx_frequency / 1000000:.6f} MHz"},
            {"label": "RX frequency", "value": f"{channel.rx_frequency / 1000000:.6f} MHz"},
            {"label": "Channel spacing", "value": f"{band['spacing_khz']:.2f} kHz"},
            {"label": "Input offset", "value": f"{band['offset_mhz']:+.5f} MHz"},
            {"label": "Modem", "value": f"{channel.modem_type.upper()} — {channel.modem_port}"},
            {"label": "Modem mode", "value": channel.modem_mode.upper()},
            {"label": "RX / TX levels", "value": f"{channel.rx_level} / {channel.tx_level}"},
            {"label": "DFSI jitter / timeout", "value": f"{channel.dfsi_jitter} ms / {channel.dfsi_call_timeout} ms"},
            {"label": "DFSI RT/RT", "value": "Enabled" if channel.dfsi_rtrt else "Disabled"},
            {"label": "DFSI full duplex", "value": "Enabled" if channel.dfsi_full_duplex else "Disabled"},
        ],
    }


def summarize_request(request: ProvisioningRequest, bundle: GeneratedBundle) -> List[Dict]:
    """Return a detailed, display-ready summary of validated generator inputs."""
    connection = request.connection
    sections = [{
        "title": "Peer and FNE connection",
        "items": [
            {"label": "Configuration type", "value": request.configuration_type.title()},
            {"label": "Identity", "value": connection.identity},
            {"label": "Peer ID", "value": str(connection.peer_id)},
            {"label": "FNE endpoint", "value": f"{connection.fne_address}:{connection.fne_port}"},
            {"label": "FNE password", "value": "••••••••"},
        ],
    }]
    sections.append({
        "title": "Logging and network behavior",
        "items": [
            {"label": "Logging levels", "value": f"display {request.logging.display_level}, file {request.logging.file_level}"},
            {"label": "Log root", "value": request.logging.file_root},
            {"label": "Log path", "value": request.logging.file_path},
            {"label": "Activity-log path", "value": request.logging.activity_file_path},
            {"label": "Syslog", "value": "Enabled" if request.logging.use_syslog else "Disabled"},
            {"label": "Encrypted connection", "value": "Enabled" if request.network_security.encrypted else "Disabled"},
            {"label": "Preshared key", "value": "Configured" if request.network_security.preshared_key else "Not configured"},
            {"label": "KMF preshared key", "value": "Configured" if request.network_security.kmf_preshared_key else "Not configured"},
            {"label": "Diagnostic transfer", "value": "Enabled" if request.network_behavior.allow_diagnostic_transfer else "Disabled"},
        ],
    })
    if request.configuration_type != "bridge":
        sections[-1]["items"].extend([
            {"label": "Disable non-authoritative logging", "value": "Enabled" if request.logging.disable_non_authoritative else "Disabled"},
            {"label": "Update lookups", "value": "Enabled" if request.network_behavior.update_lookups else "Disabled"},
            {"label": "Save lookups", "value": "Enabled" if request.network_behavior.save_lookups else "Disabled"},
            {"label": "Activity transfer", "value": "Enabled" if request.network_behavior.allow_activity_transfer else "Disabled"},
            {"label": "Status transfer", "value": "Enabled" if request.network_behavior.allow_status_transfer else "Disabled"},
        ])
    if request.configuration_type == "bridge":
        bridge = request.bridge
        sections.append({
            "title": "DVMBridge configuration",
            "items": [
                {"label": "Transmit mode", "value": bridge.tx_mode.upper()},
                {"label": "P25 System ID (hex)", "value": f"{request.protocols.p25_sys_id:03X}"},
                {"label": "P25 WACN (hex)", "value": f"{request.protocols.p25_net_id:05X}"},
                {"label": "Source ID", "value": str(bridge.source_id)},
                {"label": "Destination ID", "value": str(bridge.destination_id)},
                {"label": "Slot", "value": str(bridge.slot)},
                {"label": "Local audio", "value": "Enabled" if bridge.local_audio else "Disabled"},
                {"label": "UDP audio", "value": "Enabled" if bridge.udp_audio else "Disabled"},
                {"label": "UDP metadata", "value": "Enabled" if bridge.udp_metadata else "Disabled"},
                {"label": "UDP send", "value": f"{bridge.udp_send_address}:{bridge.udp_send_port}"},
                {"label": "UDP receive", "value": f"{bridge.udp_receive_address}:{bridge.udp_receive_port}"},
                {"label": "UDP RTP frames", "value": "Enabled" if bridge.udp_rtp_frames else "Disabled"},
                {"label": "UDP u-law", "value": "Enabled" if bridge.udp_use_ulaw else "Disabled"},
                {"label": "UDP ignore RTP timing", "value": "Enabled" if bridge.udp_ignore_rtp_timing else "Disabled"},
                {"label": "UDP continuous sequence", "value": "Enabled" if bridge.udp_continuous_sequence else "Disabled"},
                {"label": "UDP USRP", "value": "Enabled" if bridge.udp_usrp else "Disabled"},
                {"label": "UDP frame timing", "value": "Enabled" if bridge.udp_frame_timing else "Disabled"},
                {"label": "VOX sample level", "value": str(bridge.vox_sample_level)},
                {"label": "Drop time", "value": f"{bridge.drop_time_ms} ms"},
                {"label": "RTS PTT", "value": "Enabled" if bridge.rts_ptt_enable else "Disabled"},
                {"label": "RTS PTT port", "value": bridge.rts_ptt_port},
                {"label": "RTS PTT holdoff", "value": f"{bridge.rts_ptt_holdoff_ms} ms"},
                {"label": "CTS COR", "value": "Enabled" if bridge.cts_cor_enable else "Disabled"},
                {"label": "CTS COR port", "value": bridge.cts_cor_port},
                {"label": "CTS COR invert", "value": "Enabled" if bridge.cts_cor_invert else "Disabled"},
                {"label": "CTS COR holdoff", "value": f"{bridge.cts_cor_holdoff_ms} ms"},
                {"label": "Network encryption", "value": "Enabled" if request.network_security.encrypted else "Disabled"},
                {"label": "Grant demand", "value": "Enabled" if bridge.grant_demand else "Disabled"},
                {"label": "Duplicate to analog", "value": "Enabled" if bridge.duplicate_to_analog else "Disabled"},
                {"label": "Audio gains RX / TX", "value": f"{bridge.rx_audio_gain} / {bridge.tx_audio_gain}"},
                {"label": "Vocoder gains decoder / encoder", "value": f"{bridge.vocoder_decoder_gain} / {bridge.vocoder_encoder_gain}"},
                {"label": "Vocoder automatic gain", "value": "Enabled" if bridge.vocoder_auto_gain else "Disabled"},
                {"label": "Detect MDC1200", "value": "Enabled" if bridge.detect_mdc1200 else "Disabled"},
                {"label": "MDC source override", "value": "Enabled" if bridge.override_source_from_mdc else "Disabled"},
                {"label": "UDP source override", "value": "Enabled" if bridge.override_source_from_udp else "Disabled"},
                {"label": "Reset on source change", "value": "Enabled" if bridge.reset_call_for_source_change else "Disabled"},
                {"label": "Preamble leader tone", "value": "Enabled" if bridge.preamble_leader_tone else "Disabled"},
                {"label": "Preamble tone", "value": f"{bridge.preamble_tone} Hz"},
                {"label": "Preamble length", "value": f"{bridge.preamble_length} ms"},
                {"label": "Packet dump", "value": "Enabled" if bridge.packet_dump else "Disabled"},
                {"label": "Trace", "value": "Enabled" if bridge.trace else "Disabled"},
                {"label": "Debug", "value": "Enabled" if bridge.debug else "Disabled"},
                {"label": "Traffic encryption", "value": f"{bridge.tek_algorithm.upper()} key {bridge.tek_key_id}" if bridge.tek_enabled else "Disabled"},
            ],
        })
    else:
        protocols = request.protocols
        enabled = request.trunking_protocol.upper() if request.configuration_type == "trunked" else ", ".join(
            name.upper() for name in ("dmr", "p25", "nxdn") if getattr(protocols, name)
        )
        identifier_items = [
            {"label": "Template", "value": request.single_template if request.configuration_type == "single" else "Trunked"},
            {"label": "Enabled protocols", "value": enabled},
            {"label": "Site ID", "value": str(protocols.site_id)},
        ]
        if request.configuration_type == "trunked":
            identifier_items.append({"label": "Fixed mode", "value": "Enabled"})
        p25_enabled = request.trunking_protocol == "p25" if request.configuration_type == "trunked" else protocols.p25
        dmr_enabled = request.trunking_protocol == "dmr" if request.configuration_type == "trunked" else protocols.dmr
        if p25_enabled:
            identifier_items.extend([
                {"label": "P25 NAC (hex)", "value": f"{protocols.p25_nac:03X}"},
                {"label": "P25 System ID (hex)", "value": f"{protocols.p25_sys_id:03X}"},
                {"label": "P25 WACN (hex)", "value": f"{protocols.p25_net_id:05X}"},
                {"label": "P25 RFSS ID", "value": str(protocols.rfss_id)},
            ])
        if dmr_enabled:
            identifier_items.extend([
                {"label": "DMR color code", "value": str(protocols.dmr_color_code)},
                {"label": "DMR Network ID", "value": str(protocols.dmr_net_id)},
                {"label": "DMR site model", "value": protocols.dmr_site_model.title()},
            ])
        if request.configuration_type == "single" and protocols.nxdn:
            identifier_items.extend([
                {"label": "NXDN RAN", "value": str(protocols.nxdn_ran)},
                {"label": "NXDN System ID", "value": str(protocols.nxdn_sys_id)},
                {"label": "NXDN Site ID", "value": str(protocols.nxdn_site_id)},
            ])
        sections.append({
            "title": "Protocols and system identifiers",
            "items": identifier_items,
        })
        if request.configuration_type == "single":
            behavior = request.host_behavior
            fixed_mode = sum(
                bool(getattr(protocols, name)) for name in ("dmr", "p25", "nxdn")
            ) == 1
            behavior_items = [
                {"label": "Fixed mode", "value": "Enabled" if fixed_mode else "Disabled"},
                {"label": "RF talkgroup hang", "value": f"{behavior.rf_talkgroup_hang} s"},
            ]
            if not fixed_mode:
                behavior_items.extend([
                    {"label": "Mode hang", "value": f"{behavior.mode_hang} s"},
                    {"label": "RF mode hang", "value": f"{behavior.rf_mode_hang} s"},
                    {"label": "Network mode hang", "value": f"{behavior.net_mode_hang} s"},
                ])
            if protocols.dmr:
                behavior_items.extend([
                    {"label": "DMR ignore affiliation", "value": str(protocols.dmr_ignore_affiliation_check)},
                    {"label": "DMR network grant demand", "value": str(protocols.dmr_conv_net_grant_demand)},
                ])
            if protocols.p25:
                behavior_items.extend([
                    {"label": "P25 hide remote grant log", "value": str(protocols.p25_hide_remote_grant_log)},
                    {"label": "P25 ignore affiliation", "value": str(protocols.p25_ignore_affiliation_check)},
                    {"label": "P25 RF grant TG steering", "value": str(protocols.p25_allow_rf_grant_tg_steering)},
                    {"label": "P25 network grant demand", "value": str(protocols.p25_conv_net_grant_demand)},
                ])
            if protocols.nxdn:
                behavior_items.append(
                    {"label": "NXDN ignore affiliation", "value": str(protocols.nxdn_ignore_affiliation_check)}
                )
            sections.append({
                "title": "Conventional host behavior",
                "items": behavior_items,
            })
        sections.append({
            "title": "APIs and lookup behavior",
            "items": [
                {"label": "RPC endpoint", "value": f"{request.rpc.address}:{request.rpc.base_port}"},
                {"label": "RPC password", "value": "Configured" if request.rpc.password else "Not configured"},
                {"label": "REST API", "value": f"{request.rest.address}:{request.rest.base_port}" if request.rest.enabled else "Disabled"},
                {"label": "REST password", "value": "Configured" if request.rest.password else "Not configured"},
                {"label": "Update / save lookups", "value": f"{request.network_behavior.update_lookups} / {request.network_behavior.save_lookups}"},
                {"label": "Activity / status transfer", "value": f"{request.network_behavior.allow_activity_transfer} / {request.network_behavior.allow_status_transfer}"},
                {"label": "Radio-ID lookup", "value": request.lookups.radio_id_file or "Not configured"},
                {"label": "Radio-ID interval", "value": f"{request.lookups.radio_id_time} min"},
                {"label": "Radio-ID ACL", "value": "Enforced" if request.lookups.radio_id_acl else "Not enforced"},
                {"label": "Talkgroup lookup", "value": request.lookups.talkgroup_id_file or "Not configured"},
                {"label": "Talkgroup interval", "value": f"{request.lookups.talkgroup_id_time} min"},
                {"label": "Talkgroup ACL", "value": "Enforced" if request.lookups.talkgroup_id_acl else "Not enforced"},
            ],
        })
        primary_channel = _channel_summary(
            "Control channel" if request.configuration_type == "trunked" else "RF channel",
            request.channel,
        )
        primary_channel["items"] = [{
            "label": "RPC endpoint",
            "value": f"{request.rpc.address}:{request.rpc.base_port}",
        }] + primary_channel["items"]
        sections.append(primary_channel)
        for index, channel in enumerate(
            request.voice_channels if request.configuration_type == "trunked" else [], 1
        ):
            section = _channel_summary(f"Voice channel {index}", channel)
            connection = request.voice_connections[index - 1]
            section["items"] = [
                {"label": "Peer", "value": f"{connection.peer_id} — {connection.identity}"},
                {"label": "FNE endpoint", "value": f"{connection.fne_address}:{connection.fne_port}"},
                {"label": "FNE password", "value": "••••••••"},
                {"label": "RPC endpoint", "value": f"{request.rpc.address}:{request.rpc.base_port + index}"},
            ] + section["items"]
            sections.append(section)
        site = request.site
        sections.append({
            "title": "Site and CW identification",
            "items": [
                {"label": "Location", "value": site.location},
                {"label": "Latitude", "value": str(site.latitude)},
                {"label": "Longitude", "value": str(site.longitude)},
                {"label": "Height", "value": f"{site.height} m"},
                {"label": "Power", "value": f"{site.power} W"},
                {"label": "CW ID", "value": "Enabled" if site.cw_enabled else "Disabled"},
                {"label": "CW callsign", "value": site.cw_callsign},
                {"label": "CW interval", "value": f"{site.cw_interval} min"},
            ],
        })
    sections.append({
        "title": "Generated artifacts",
        "items": [{"label": "File", "value": item.filename} for item in bundle.files],
    })
    return sections

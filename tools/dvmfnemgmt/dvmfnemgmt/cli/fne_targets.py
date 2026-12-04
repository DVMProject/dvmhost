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
"""Target selection and per-FNE execution shared by REST-backed CLI commands."""


def add_fne_target_arguments(parser):
    """Add mutually exclusive endpoint selectors to a command parser."""
    group = parser.add_mutually_exclusive_group()
    group.add_argument('--target', help='Configured FNE target ID or name')
    group.add_argument('--all-targets', action='store_true', help='Use all enabled FNE targets')


def select_fne_targets(config, target=None):
    """Resolve enabled configured targets, rejecting missing or ambiguous selectors."""
    targets = config.enabled_fne_health_targets()
    if target is not None:
        matches = [entry for entry in targets if entry.id == target]
        if not matches:
            matches = [entry for entry in targets if entry.name.casefold() == target.casefold()]
        if len(matches) != 1:
            raise ValueError('Unknown, disabled, or ambiguous FNE target; use show fne targets')
        targets = matches
    if not targets:
        raise ValueError('No enabled FNE targets configured')
    return targets


def run_fne_command(shell, args, command, params=(), formatter=None,
                    success_message=None, default_api=None, include_version=False,
                    client_factory=None):
    """Run a REST command on selected FNEs, keeping failures independent."""
    target = getattr(args, 'target', None)
    all_targets = getattr(args, 'all_targets', False)
    if target is None and not all_targets:
        selected = [('default', default_api if default_api is not None else shell.system_api)]
    else:
        try:
            targets = select_fne_targets(shell.config, target)
        except ValueError as exc:
            shell.perror(str(exc))
            return
        selected = [(f'{entry.name} [{entry.id}]', client_factory(
            host=entry.host, port=entry.port, password=entry.password,
            use_ssl=entry.use_ssl, verify_ssl=entry.verify_ssl, max_retries=0,
        )) for entry in targets]

    successes = 0
    for label, client in selected:
        scheme = 'https' if client.use_ssl else 'http'
        shell.poutput(f'FNE {label} ({scheme}://{client.host}:{client.port})')
        try:
            result = client.call(command, *params)
            if not result.get('success'):
                shell._display_api_error(result)
                continue
            if formatter is not None:
                if include_version:
                    version = client.call('version')
                    formatter(result, version.get('version', 'N/A') if version.get('success') else 'N/A')
                else:
                    formatter(result)
            if success_message:
                shell.poutput(f'[  OK  ] {success_message}')
            successes += 1
        except Exception as exc:
            shell.perror(f'FNE {label}: {exc}')
    if all_targets:
        shell.poutput(f'FNE results: {successes}/{len(selected)} succeeded')

# SPDX-License-Identifier: GPL-2.0-only
#/*
# * Digital Voice Modem - CMake Build System
# * GPLv2 Open Source. Use is subject to license terms.
# * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
# *
# *  Copyright (C) 2022,2024,2025 Bryan Biedenkapp, N2PLL
# *  Copyright (C) 2022 Natalie Moore
# *
# */
#
# Install the FNE management application separately from the DVM binaries.
# Python environment setup and live configuration are managed by the operator.
#
add_custom_target(install-dvmfnemgmt
    COMMAND ${CMAKE_COMMAND}
        "-DDVMFNEMGMT_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tools/dvmfnemgmt"
        "-DDVMFNEMGMT_INSTALL_DIR=/opt/dvmfnemgmt"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/InstallFNEManagement.cmake"
    COMMENT "Installing FNE management application to /opt/dvmfnemgmt"
    VERBATIM)

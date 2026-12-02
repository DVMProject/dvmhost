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
# Helper target to force strip binaries.
#
if (NOT TARGET strip)
    if (CROSS_COMPILE_ARM)
        if (ENABLE_TUI_SUPPORT AND (NOT DISABLE_TUI_APPS))
            add_custom_target(strip
                    COMMAND arm-linux-gnueabihf-strip -s dvmhost
                    COMMAND arm-linux-gnueabihf-strip -s dvmfne
                    COMMAND arm-linux-gnueabihf-strip -s dvmcmd
                    COMMAND arm-linux-gnueabihf-strip -s sysview
                    COMMAND arm-linux-gnueabihf-strip -s tged
                    COMMAND arm-linux-gnueabihf-strip -s peered
                    COMMAND arm-linux-gnueabihf-strip -s dvmbridge
                    COMMAND arm-linux-gnueabihf-strip -s dvmpatch)
        else()
            add_custom_target(strip
                    COMMAND arm-linux-gnueabihf-strip -s dvmhost
                    COMMAND arm-linux-gnueabihf-strip -s dvmfne
                    COMMAND arm-linux-gnueabihf-strip -s dvmcmd
                    COMMAND arm-linux-gnueabihf-strip -s dvmbridge
                    COMMAND arm-linux-gnueabihf-strip -s dvmpatch)
        endif (ENABLE_TUI_SUPPORT AND (NOT DISABLE_TUI_APPS))
    elseif (CROSS_COMPILE_AARCH64)
        if (ENABLE_TUI_SUPPORT AND (NOT DISABLE_TUI_APPS))
            add_custom_target(strip
                COMMAND aarch64-linux-gnu-strip -s dvmhost
                COMMAND aarch64-linux-gnu-strip -s dvmfne
                COMMAND aarch64-linux-gnu-strip -s dvmcmd
                COMMAND aarch64-linux-gnu-strip -s sysview
                COMMAND aarch64-linux-gnu-strip -s tged
                COMMAND aarch64-linux-gnu-strip -s peered
                COMMAND aarch64-linux-gnu-strip -s dvmbridge
                COMMAND aarch64-linux-gnu-strip -s dvmpatch)
        else()
            add_custom_target(strip
                COMMAND aarch64-linux-gnu-strip -s dvmhost
                COMMAND aarch64-linux-gnu-strip -s dvmfne
                COMMAND aarch64-linux-gnu-strip -s dvmcmd
                COMMAND aarch64-linux-gnu-strip -s dvmbridge
                COMMAND aarch64-linux-gnu-strip -s dvmpatch)
        endif (ENABLE_TUI_SUPPORT AND (NOT DISABLE_TUI_APPS))
    else()
        if (ENABLE_TUI_SUPPORT AND (NOT DISABLE_TUI_APPS))
            add_custom_target(strip
                COMMAND strip -s dvmhost
                COMMAND strip -s dvmfne
                COMMAND strip -s dvmcmd
                COMMAND strip -s sysview
                COMMAND strip -s tged
                COMMAND strip -s peered
                COMMAND strip -s dvmbridge
                COMMAND strip -s dvmpatch)
        else()
            add_custom_target(strip
                COMMAND strip -s dvmhost
                COMMAND strip -s dvmfne
                COMMAND strip -s dvmcmd
                COMMAND strip -s dvmbridge
                COMMAND strip -s dvmpatch)
        endif (ENABLE_TUI_SUPPORT AND (NOT DISABLE_TUI_APPS))
    endif (CROSS_COMPILE_ARM)
endif (NOT TARGET strip)

// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Digital Voice Modem - Common Library
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 DVMProject Authors
 *
 */
/**
 * @file MultiKey.h
 * @ingroup network_core
 */
#if !defined(__NETWORK_MULTI_KEY_H__)
#define __NETWORK_MULTI_KEY_H__

#include "common/Defines.h"

#include <vector>

namespace network
{
    // RPTC ACK byte 6. Older peers only inspect the metadata-port bit.
    const uint8_t RPTC_CAP_MULTI_KEY = 0x40U;
    const uint8_t MULTI_KEY_MAX_COUNT = 16U;

    // Network prefix, KMM header, decryption instructions and empty keyset header.
    const int KEY_KMM_MIN_LENGTH = 11 + 10 + 4 + 4;

    /**
     * @brief Bounded, single-algorithm TEK request. The RID is shared by the entire batch.
     * @ingroup network_core
     */
    struct MultiKeyRequest {
        uint32_t rid = 0U;
        uint8_t algId = 0U;
        std::vector<uint16_t> kids;

        /** @brief Encode the network payload, or return an empty vector for an invalid batch. */
        std::vector<uint8_t> encode() const;
        /** @brief Validate the entire network payload before publishing any requested IDs. */
        bool decode(const uint8_t* data, uint32_t length);
    };

    /** @brief Validate a complete MULTI_KEY_RSP before passing it to the KMM decoder. */
    bool validMultiKeyResponse(const uint8_t* data, uint32_t length);
}

#endif // __NETWORK_MULTI_KEY_H__

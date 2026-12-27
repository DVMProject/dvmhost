// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Digital Voice Modem - Common Library
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 DVMProject Authors
 *
 */
#include "Defines.h"
#include "network/MultiKey.h"
#include "network/BaseNetwork.h"
#include "p25/P25Defines.h"

#include <algorithm>

namespace
{
    const uint32_t PREFIX = 11U;
    const uint32_t REQUEST_HEADER = PREFIX + 5U;

    bool validIds(const std::vector<uint16_t>& kids)
    {
        if (kids.empty() || kids.size() > network::MULTI_KEY_MAX_COUNT)
            return false;
        for (auto it = kids.begin(); it != kids.end(); ++it) {
            if (*it == 0U || std::find(kids.begin(), it, *it) != it)
                return false;
        }
        return true;
    }
}

/* Encode the RID once, followed by the algorithm, count and big-endian KIDs. */

std::vector<uint8_t> network::MultiKeyRequest::encode() const
{
    if (rid > 0xFFFFFFU || algId == 0U || algId == P25DEF::ALGO_UNENCRYPT || !validIds(kids))
        return {};

    std::vector<uint8_t> payload(REQUEST_HEADER + 2U * kids.size(), 0U);
    SET_UINT24(rid, payload, PREFIX);
    payload[PREFIX + 3U] = algId;
    payload[PREFIX + 4U] = static_cast<uint8_t>(kids.size());
    for (size_t i = 0U; i < kids.size(); ++i) {
        SET_UINT16(kids[i], payload, REQUEST_HEADER + 2U * i);
    }
    return payload;
}

/* Decode a bounded request without accepting partial lists. */

bool network::MultiKeyRequest::decode(const uint8_t* data, uint32_t length)
{
    if (data == nullptr || length < REQUEST_HEADER)
        return false;

    const uint8_t algorithm = data[PREFIX + 3U];
    const uint8_t count = data[PREFIX + 4U];
    if (algorithm == 0U || algorithm == P25DEF::ALGO_UNENCRYPT || count == 0U ||
        count > MULTI_KEY_MAX_COUNT || length != REQUEST_HEADER + 2U * count)
        return false;

    std::vector<uint16_t> ids;
    for (uint8_t i = 0U; i < count; ++i) {
        const uint16_t kid = GET_UINT16(data, REQUEST_HEADER + 2U * i);
        ids.push_back(kid);
    }
    if (!validIds(ids))
        return false;

    rid = GET_UINT24(data, PREFIX);
    algId = algorithm;
    kids.swap(ids);
    return true;
}

/* Only accept the fixed, unnamed TEK profile produced by the FNE. */

bool network::validMultiKeyResponse(const uint8_t* data, uint32_t length)
{
    // KMMModifyKey::fullLength includes the trailing reserved byte after the keyset.
    const uint32_t fixedLength = PREFIX + 19U;
    if (data == nullptr || length < fixedLength)
        return false;

    const uint8_t* kmm = data + PREFIX;
    const uint16_t kmmLength = GET_UINT16(kmm, 1U);
    const uint8_t format = kmm[10U];
    const uint8_t keyLength = kmm[16U];
    const uint8_t count = kmm[17U];
    if (kmm[0U] != P25DEF::KMM_MessageType::MODIFY_KEY_CMD || kmm[3U] != 0U ||
        kmmLength != length - PREFIX - 3U ||
        (format != P25DEF::KMM_DECRYPT_INSTRUCT_NONE && format != KMM_DECRYPT_PEER_ENC) ||
        kmm[11U] == 0U || kmm[11U] == P25DEF::ALGO_UNENCRYPT || kmm[11U] != kmm[15U] ||
        keyLength == 0U || keyLength > P25DEF::MAX_ENC_KEY_LENGTH_BYTES ||
        (format == KMM_DECRYPT_PEER_ENC && keyLength != P25DEF::MAX_ENC_KEY_LENGTH_BYTES) ||
        count == 0U || count > MULTI_KEY_MAX_COUNT || length != fixedLength + count * (5U + keyLength))
        return false;

    std::vector<uint16_t> ids;
    for (uint8_t i = 0U; i < count; ++i) {
        const uint32_t offset = 18U + i * (5U + keyLength);
        if (kmm[offset] != P25DEF::KMM_KEY_FORMAT_TEK)
            return false;
        const uint16_t kid = GET_UINT16(kmm, offset + 3U);
        ids.push_back(kid);
    }
    return validIds(ids);
}

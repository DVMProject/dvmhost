// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Digital Voice Modem - Common Library
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2022,2024 Bryan Biedenkapp, N2PLL
 *
 */
#include "Defines.h"
#include "p25/lc/tsbk/mbt/MBT_IOSP_GRP_AFF.h"
#include "Log.h"
#include "Utils.h"

using namespace p25;
using namespace p25::defines;
using namespace p25::lc;
using namespace p25::lc::tsbk;

#include <cassert>

// ---------------------------------------------------------------------------
//  Public Class Members
// ---------------------------------------------------------------------------

/* Initializes a new instance of the MBT_IOSP_GRP_AFF class. */

MBT_IOSP_GRP_AFF::MBT_IOSP_GRP_AFF() : AMBT(),
    m_announceGroup(WUID_ALL)
{
    m_lco = TSBKO::IOSP_GRP_AFF;
}

/* Decode a alternate trunking signalling block. */

bool MBT_IOSP_GRP_AFF::decodeMBT(const data::DataHeader& dataHeader, const data::DataBlock* blocks)
{
    assert(blocks != nullptr);

    DECLARE_UINT8_ARRAY(pduUserData, P25_PDU_UNCONFIRMED_LENGTH_BYTES * dataHeader.getBlocksToFollow());

    bool ret = AMBT::decode(dataHeader, blocks, pduUserData);
    if (!ret)
        return false;

    ulong64_t tsbkValue = AMBT::toValue(dataHeader, pduUserData);

    if (m_mfId == P25DEF::MFG_MOT) {
        m_sysId = (uint32_t)((dataHeader.getAMBTField8() & 0x0FU) << 8) |
            ((dataHeader.getAMBTField9() & 0xFFU) << 0);                            // System ID
        m_dstId = (uint32_t)((tsbkValue >> 24) & 0xFFFFU);                          // Talkgroup Address
    } else {
        m_netId = (uint32_t)((tsbkValue >> 44) & 0xFFFFFU);                         // Network ID
        m_sysId = (uint32_t)((tsbkValue >> 32) & 0xFFFU);                           // System ID
        m_dstId = (uint32_t)((tsbkValue >> 16) & 0xFFFFU);                          // Talkgroup Address
    }
    m_srcId = dataHeader.getLLId();                                                 // Source Radio Address

    return true;
}

/* Encode a alternate trunking signalling block. */

void MBT_IOSP_GRP_AFF::encodeMBT(data::DataHeader& dataHeader, uint8_t* pduUserData)
{
    assert(pduUserData != nullptr);

    dataHeader.setBlocksToFollow(2U);

    dataHeader.setAMBTField8((s_siteData.netId() >> 12) & 0xFFU);                   // Network ID (b19-12)
    dataHeader.setAMBTField9((s_siteData.netId() >> 4) & 0xFFU);                    // Network ID (b11-b4)

    /** Block 1 */
    pduUserData[0U] = ((s_siteData.netId() & 0x0FU) << 4) +                         // Network ID (b3-b0)
        ((s_siteData.sysId() >> 8) & 0xFFU);                                        // System ID (b11-b8)
    pduUserData[1U] = (s_siteData.sysId() & 0xFFU);                                 // System ID (b7-b0)

    SET_UINT16(m_dstId, pduUserData, 2U);                                           // Group ID
    SET_UINT16(m_announceGroup, pduUserData, 4U);                                   // Announcement Group
    SET_UINT16(m_dstId, pduUserData, 6U);                                           // Talkgroup Address

    /** Block 2 */
    ::memset(pduUserData + 12U, 0x00U, 7U);

    AMBT::encode(dataHeader, pduUserData);
}

/* Returns a string that represents the current TSBK. */

std::string MBT_IOSP_GRP_AFF::toString(bool isp)
{
    return (isp) ? std::string("TSBKO, IOSP_GRP_AFF (Group Affiliation Request)") :
        std::string("TSBKO, IOSP_GRP_AFF (Group Affiliation Response)");
}

// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Test Suite
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 */
/*
 * Loops known air interface LDUs through the real V.24 transmit path (convertFromAirV24) and
 * back through the real V.24 receive path (convertToAirV24), then checks the LDUs the receive
 * path hands to the P25 controller.
 */
#include "host/Defines.h"
#include "common/p25/P25Defines.h"
#include "common/p25/P25Utils.h"
#include "common/p25/Sync.h"
#include "common/p25/NID.h"
#include "common/p25/Audio.h"
#include "common/p25/lc/LC.h"
#include "common/p25/data/LowSpeedData.h"
#include "common/p25/dfsi/DFSIDefines.h"
#include "common/p25/dfsi/frames/Frames.h"
#include "common/RingBuffer.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// test-only access to the private V.24 conversion helpers and queues
#define private public
#define protected public
#include "host/modem/ModemV24.h"
#include "host/modem/port/ModemNullPort.h"
#undef private
#undef protected

#include "common/lookups/ChannelLookup.h"
#include "common/lookups/IdenTableLookup.h"
#include "common/lookups/RSSIInterpolator.h"
#include "common/lookups/RadioIdLookup.h"
#include "common/lookups/RadioAliasLookup.h"
#include "common/lookups/TalkgroupRulesLookup.h"
#include "common/network/NetRPC.h"
#include "host/p25/Control.h"
#include "host/HostTestHooks.h"

extern ::network::NetRPC* g_RPC;

using namespace modem;
using namespace p25;
using namespace p25::defines;
using namespace p25::dfsi::defines;

namespace {
    const uint32_t TEST_NAC = 0x293U;
    const uint32_t SUPERFRAMES = 20U;
    const uint32_t QUEUE_SIZE = 65536U;

    struct LoopbackResult {
        uint32_t ldus = 0U;
        uint32_t ldusWithTrailer = 0U;
        uint32_t alteredFrames[9U] = { 0U };   // per voice frame position, after FEC
        uint32_t alteredLastByte = 0U;         // LDU payload byte 215 differs from the transmitted LDU
        std::vector<uint32_t> reportedErrors;  // trailer value, per LDU carrying one
    };

    uint32_t s_lcg = 0x12345678U;
    uint8_t nextByte()
    {
        s_lcg = s_lcg * 1103515245U + 12345U;
        return (uint8_t)(s_lcg >> 16);
    }

    /** @brief Builds an air interface LDU (2 tag bytes + 216 payload bytes) with the given IMBE. */
    void buildLDU(uint8_t* frame, DUID::E duid, const uint8_t imbe[9U][RAW_IMBE_LENGTH_BYTES])
    {
        ::memset(frame, 0x00U, P25_LDU_FRAME_LENGTH_BYTES + 2U);
        frame[0U] = TAG_DATA;
        frame[1U] = 0x00U;

        Sync::addP25Sync(frame + 2U);

        NID nid(TEST_NAC);
        nid.encode(frame + 2U, duid);

        lc::LC lc;
        lc.setLCO(LCO::GROUP);
        lc.setMFId(MFG_STANDARD);
        lc.setSrcId(1234567U);
        lc.setDstId(1U);
        lc.setGroup(true);
        lc.setAlgId(ALGO_UNENCRYPT);
        lc.setKId(0U);
        uint8_t mi[MI_LENGTH_BYTES];
        ::memset(mi, 0x00U, MI_LENGTH_BYTES);
        lc.setMI(mi);

        if (duid == DUID::LDU1)
            lc.encodeLDU1(frame + 2U);
        else
            lc.encodeLDU2(frame + 2U);

        data::LowSpeedData lsd;
        lsd.process(frame + 2U);

        Audio audio;
        for (uint32_t n = 0U; n < 9U; n++)
            audio.encode(frame + 2U, imbe[n], n);

        // same status bit pattern the V.24 receive path regenerates
        P25Utils::addStatusBits(frame + 2U, P25_LDU_FRAME_LENGTH_BITS, true, false);
    }

    /** @brief Moves every V.24 frame the transmit path queued into the receive path, optionally adding reported errors. */
    void loopTxToRx(ModemV24& v24, uint8_t injectErrors)
    {
        while (v24.m_txP25Queue.dataSize() >= 2U) {
            uint8_t lenBytes[2U];
            v24.m_txP25Queue.get(lenBytes, 2U);
            uint16_t len = (lenBytes[0U] << 8) | lenBytes[1U];

            // tag (1) + timestamp (8) + short frame header (4) + DFSI frame (len - 4)
            std::vector<uint8_t> entry(len + 9U);
            v24.m_txP25Queue.get(entry.data(), len + 9U);

            // header[3] is the 0x00 pad byte the receive path skips
            uint8_t* dfsi = entry.data() + 12U;
            uint32_t dfsiLen = len - 4U + 1U;

            // the Quantar reports voice errors per frame; inject some on LDU1 voice 5
            if (injectErrors > 0U && dfsi[1U] == DFSIFrameType::LDU1_VOICE5) {
                dfsi[1U + 16U] = (uint8_t)((dfsi[1U + 16U] & ~0x3CU) | ((injectErrors & 0x0FU) << 2));
                p25::dfsi::frames::MotFullRateVoice check(dfsi + 1U);
                REQUIRE(check.getTotalErrors() == injectErrors);
            }

            v24.convertToAirV24(dfsi, dfsiLen);
        }
    }

    LoopbackResult runLoopback(uint8_t injectErrors)
    {
        // the modem owns and deletes its port
        ModemV24 v24(new modem::port::ModemNullPort(), true, QUEUE_SIZE, QUEUE_SIZE, false, 200U, false, false, false, false);
        v24.setP25NAC(TEST_NAC);

        LoopbackResult result;
        uint8_t imbe[9U][RAW_IMBE_LENGTH_BYTES];
        uint8_t sent[P25_LDU_FRAME_LENGTH_BYTES + 2U];
        uint8_t rx[P25_PDU_FRAME_LENGTH_BYTES + 8U];

        for (uint32_t sf = 0U; sf < SUPERFRAMES * 2U; sf++) {
            DUID::E duid = (sf & 1U) ? DUID::LDU2 : DUID::LDU1;
            for (uint32_t n = 0U; n < 9U; n++)
                for (uint32_t i = 0U; i < RAW_IMBE_LENGTH_BYTES; i++)
                    imbe[n][i] = nextByte();

            buildLDU(sent, duid, imbe);
            v24.convertFromAirV24(sent, P25_LDU_FRAME_LENGTH_BYTES + 2U, false);
            loopTxToRx(v24, injectErrors);

            uint32_t len;
            while ((len = v24.readP25Frame(rx)) > 0U) {
                NID nid(TEST_NAC);
                if (len < P25_LDU_FRAME_LENGTH_BYTES + 2U || !nid.decode(rx + 2U))
                    continue;
                if (nid.getDUID() != duid)
                    continue;

                result.ldus++;
                if (len == P25_LDU_FRAME_LENGTH_BYTES + 4U) {
                    result.ldusWithTrailer++;
                    result.reportedErrors.push_back((rx[218U] << 8) | rx[219U]);
                }

                if (rx[2U + 215U] != sent[2U + 215U])
                    result.alteredLastByte++;

                // what the P25 controller does before sending audio to the network
                Audio audio;
                audio.process(rx + 2U);
                for (uint32_t n = 0U; n < 9U; n++) {
                    uint8_t out[RAW_IMBE_LENGTH_BYTES];
                    audio.decode(rx + 2U, out, n);
                    if (::memcmp(out, imbe[n], RAW_IMBE_LENGTH_BYTES) != 0)
                        result.alteredFrames[n]++;
                }
            }
        }

        return result;
    }
}

TEST_CASE("V.24 loopback LDUs carry the transmitted voice unchanged", "[p25][dfsi][v24][v24-loopback]")
{
    LoopbackResult r = runLoopback(0U);

    std::string summary = "LDUs received: " + std::to_string(r.ldus) + " of " + std::to_string(SUPERFRAMES * 2U) +
        ", payload byte 215 altered: " + std::to_string(r.alteredLastByte) + ", altered voice frames by position:";
    for (uint32_t n = 0U; n < 9U; n++)
        summary += " " + std::to_string(r.alteredFrames[n]);
    WARN(summary);

    REQUIRE(r.ldus == SUPERFRAMES * 2U);
    CHECK(r.alteredLastByte == 0U);
    for (uint32_t n = 0U; n < 9U; n++) {
        INFO("voice frame position " << (n + 1U));
        CHECK(r.alteredFrames[n] == 0U);
    }
}

TEST_CASE("V.24 loopback LDU1 carries the voice errors the Quantar reported", "[p25][dfsi][v24][v24-loopback]")
{
    const uint8_t injected = 3U;
    LoopbackResult r = runLoopback(injected);

    std::string summary = "LDUs with error trailer: " + std::to_string(r.ldusWithTrailer) + " of " + std::to_string(r.ldus) + ", values:";
    for (size_t i = 0U; i < r.reportedErrors.size() && i < 6U; i++)
        summary += " " + std::to_string(r.reportedErrors[i]);
    WARN(summary);

    REQUIRE(r.ldus == SUPERFRAMES * 2U);
    REQUIRE(r.ldusWithTrailer == r.ldus);

    // even-indexed entries are LDU1 (3 injected errors), odd are LDU2 (none injected)
    for (size_t i = 0U; i < r.reportedErrors.size(); i++) {
        INFO("LDU " << i);
        CHECK(r.reportedErrors[i] == ((i & 1U) ? 0U : injected));
    }
}

TEST_CASE("V.24 reported voice errors reach the P25 call totals, including the call's first LDU1", "[p25][dfsi][v24][v24-loopback]")
{
    const uint8_t injected = 3U;
    const uint32_t superframes = 4U;

    ::network::NetRPC rpc("127.0.0.1", 1U, 0U, "test", false);
    g_RPC = &rpc;

    ::lookups::ChannelLookup chLookup;
    ::lookups::RadioIdLookup ridLookup("", 0U, false, false);
    ::lookups::RadioAliasLookup ridAliasLookup("", 0U, false);
    ::lookups::TalkgroupRulesLookup tidLookup("", 0U, false, false);
    ::lookups::IdenTableLookup idenLookup("", 0U);
    ::lookups::RSSIInterpolator rssiMapper;
    ridAliasLookup.clear();

    // the modem owns and deletes its port; the P25 controller treats a ModemV24 as a DFSI modem
    ModemV24 v24(new modem::port::ModemNullPort(), true, QUEUE_SIZE, QUEUE_SIZE, false, 200U, false, false, false, false);
    v24.setP25NAC(TEST_NAC);

    {
        p25::Control control(true, TEST_NAC, 1U, 4096U, &v24, nullptr, 5U, 2U, false, &chLookup, &ridLookup, &ridAliasLookup,
            &tidLookup, &idenLookup, &rssiMapper, false, false, false, false, false);

        uint8_t imbe[9U][RAW_IMBE_LENGTH_BYTES];
        uint8_t sent[P25_LDU_FRAME_LENGTH_BYTES + 2U];
        uint8_t rx[P25_PDU_FRAME_LENGTH_BYTES + 8U];

        uint32_t ldu1Seen = 0U;
        std::vector<uint32_t> totalsAfterLDU1;

        for (uint32_t sf = 0U; sf < superframes * 2U; sf++) {
            DUID::E duid = (sf & 1U) ? DUID::LDU2 : DUID::LDU1;
            for (uint32_t n = 0U; n < 9U; n++)
                for (uint32_t i = 0U; i < RAW_IMBE_LENGTH_BYTES; i++)
                    imbe[n][i] = nextByte();

            buildLDU(sent, duid, imbe);
            v24.convertFromAirV24(sent, P25_LDU_FRAME_LENGTH_BYTES + 2U, false);
            loopTxToRx(v24, injected);

            uint32_t len;
            while ((len = v24.readP25Frame(rx)) > 0U) {
                bool isLDU1 = false;
                NID nid(TEST_NAC);
                if (len >= P25_LDU_FRAME_LENGTH_BYTES + 2U && nid.decode(rx + 2U))
                    isLDU1 = (nid.getDUID() == DUID::LDU1);

                control.processFrame(rx, len);

                if (isLDU1) {
                    ldu1Seen++;
                    totalsAfterLDU1.push_back(HostTestHooks::p25RFErrs(control));
                }
            }

            // simplex controller should not repeat anything, but never loop its output back as received audio
            v24.m_txP25Queue.clear();
        }

        std::string summary = "LDU1s processed: " + std::to_string(ldu1Seen) + ", call error total after each LDU1:";
        for (uint32_t t : totalsAfterLDU1)
            summary += " " + std::to_string(t);
        WARN(summary);

        REQUIRE(HostTestHooks::p25RFState(control) == RS_RF_AUDIO);
        REQUIRE(ldu1Seen == superframes);
        for (size_t i = 0U; i < totalsAfterLDU1.size(); i++) {
            INFO("after LDU1 #" << (i + 1U) << " of the call");
            CHECK(totalsAfterLDU1[i] == injected * (i + 1U));
        }
    }

    g_RPC = nullptr;
}

// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Test Suite
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Tim Sawyer, WD6AWP
 *
 */
#include "common/Defines.h"
#include "common/p25/P25Defines.h"
#include "patch/mmdvm/P25Network.h"

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <vector>

using namespace p25::defines;

// ---------------------------------------------------------------------------
//  Constants
// ---------------------------------------------------------------------------

// where each voice frame lives in a DVM LDU buffer
static const uint32_t LDU_OFFSETS[] = { 10U, 26U, 55U, 80U, 105U, 130U, 155U, 180U, 204U };
// where MMDVMHost reads each voice frame from its record (see MMDVMHost P25Network.cpp)
static const uint32_t RECORD_OFFSETS[] = { 10U, 1U, 5U, 5U, 5U, 5U, 5U, 5U, 4U };
static const uint32_t RECORD_LENGTHS[] = { 22U, 14U, 17U, 17U, 17U, 17U, 17U, 17U, 16U };

// ---------------------------------------------------------------------------
//  Class Declaration
// ---------------------------------------------------------------------------

/**
 * @brief Loopback UDP endpoint standing in for the MMDVM P25 gateway.
 */
class FakeP25Gateway {
public:
    /**
     * @brief Initializes a new instance of the FakeP25Gateway class.
     */
    FakeP25Gateway()
    {
#if defined(_WIN32)
        WSAData data;
        ::WSAStartup(MAKEWORD(2, 2), &data);
#endif // defined(_WIN32)
        m_fd = ::socket(AF_INET, SOCK_DGRAM, 0);

        sockaddr_in address = {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t addrLen = sizeof(address);
        if (::bind(m_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
            ::getsockname(m_fd, reinterpret_cast<sockaddr*>(&address), &addrLen) == 0)
            m_port = ntohs(address.sin_port);

#if defined(_WIN32)
        DWORD timeout = 250U;
        ::setsockopt(m_fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
#else
        timeval timeout = {};
        timeout.tv_usec = 250000;
        ::setsockopt(m_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
#endif // defined(_WIN32)
    }
    /**
     * @brief Finalizes an instance of the FakeP25Gateway class.
     */
    ~FakeP25Gateway()
    {
#if defined(_WIN32)
        ::closesocket(m_fd);
        ::WSACleanup();
#else
        ::close(m_fd);
#endif // defined(_WIN32)
    }

    /**
     * @brief Reads every record received so far.
     * @returns std::vector<std::vector<uint8_t>> Received records, in order.
     */
    std::vector<std::vector<uint8_t>> receiveAll()
    {
        std::vector<std::vector<uint8_t>> records;
        uint8_t buffer[100U];
        while (true) {
            int len = (int)::recv(m_fd, reinterpret_cast<char*>(buffer), sizeof(buffer), 0);
            if (len <= 0)
                return records;
            records.emplace_back(buffer, buffer + len);
        }
    }

    uint16_t port() const { return m_port; }

private:
#if defined(_WIN32)
    SOCKET m_fd;
#else
    int m_fd;
#endif // defined(_WIN32)
    uint16_t m_port = 0U;
};

// ---------------------------------------------------------------------------
//  Global Functions
// ---------------------------------------------------------------------------

/* Fills an LDU buffer with a different, recognizable pattern in each voice frame. */

static void fillLDU(uint8_t* ldu, uint8_t seed)
{
    ::memset(ldu, 0x00U, 9U * 25U);
    for (uint32_t n = 0U; n < 9U; n++) {
        for (uint32_t i = 0U; i < RAW_IMBE_LENGTH_BYTES; i++)
            ldu[LDU_OFFSETS[n] + i] = (uint8_t)(seed + (n * 0x10U) + i + 1U);
    }
}

// ---------------------------------------------------------------------------
//  Tests
// ---------------------------------------------------------------------------

TEST_CASE("MMDVM P25 records carry every IMBE where MMDVMHost reads it", "[patch][mmdvm-p25]")
{
    FakeP25Gateway gateway;
    REQUIRE(gateway.port() != 0U);

    mmdvm::P25Network network("127.0.0.1", gateway.port(), 0U, false);
    REQUIRE(network.open());

    uint8_t ldu1[9U * 25U], ldu2[9U * 25U];
    fillLDU(ldu1, 0x00U);
    fillLDU(ldu2, 0x05U);

    p25::lc::LC control;
    p25::data::LowSpeedData lsd;
    lsd.setLSD1(0xA5U);
    lsd.setLSD2(0x5AU);

    REQUIRE(network.writeLDU1(ldu1, control, lsd, false));
    REQUIRE(network.writeLDU2(ldu2, control, lsd, false));
    for (uint32_t n = 0U; n < 18U; n++)
        network.clock(20U);

    auto records = gateway.receiveAll();
    REQUIRE(records.size() == 18U);

    for (uint32_t n = 0U; n < 18U; n++) {
        const uint8_t* ldu = (n < 9U) ? ldu1 : ldu2;
        const uint32_t v = n % 9U;
        INFO("voice frame " << (n + 1U));

        REQUIRE(records[n].size() == RECORD_LENGTHS[v]);
        CHECK(records[n][0U] == 0x62U + n);
        CHECK(::memcmp(records[n].data() + RECORD_OFFSETS[v], ldu + LDU_OFFSETS[v], RAW_IMBE_LENGTH_BYTES) == 0);

        // the last record of each LDU also carries the low speed data
        if (v == 8U) {
            CHECK(records[n][1U] == 0xA5U);
            CHECK(records[n][2U] == 0x5AU);
            CHECK(records[n][3U] == 0x02U);
        }
    }

    network.close();
}

TEST_CASE("MMDVM P25 record pacing does not fall behind on uneven ticks", "[patch][mmdvm-p25]")
{
    FakeP25Gateway gateway;
    REQUIRE(gateway.port() != 0U);

    mmdvm::P25Network network("127.0.0.1", gateway.port(), 0U, false);
    REQUIRE(network.open());

    uint8_t ldu[9U * 25U];
    fillLDU(ldu, 0x00U);

    p25::lc::LC control;
    p25::data::LowSpeedData lsd;
    REQUIRE(network.writeLDU1(ldu, control, lsd, false));
    REQUIRE(network.writeLDU2(ldu, control, lsd, false));

    // the first record goes out on the first tick, the other 17 need 17 * 20 = 340 ms;
    // 3 ms ticks never land exactly on 20 ms, 114 of them cover 342 ms
    for (uint32_t n = 0U; n < 113U; n++)
        network.clock(3U);
    CHECK(gateway.receiveAll().size() == 17U);

    network.clock(3U);
    CHECK(gateway.receiveAll().size() == 1U);

    network.close();
}

TEST_CASE("MMDVM P25 record pacing does not burst after a stall", "[patch][mmdvm-p25]")
{
    FakeP25Gateway gateway;
    REQUIRE(gateway.port() != 0U);

    mmdvm::P25Network network("127.0.0.1", gateway.port(), 0U, false);
    REQUIRE(network.open());

    uint8_t ldu[9U * 25U];
    fillLDU(ldu, 0x00U);

    p25::lc::LC control;
    p25::data::LowSpeedData lsd;
    REQUIRE(network.writeLDU1(ldu, control, lsd, false));

    network.clock(1U);
    network.clock(100U);
    for (uint32_t n = 0U; n < 10U; n++)
        network.clock(1U);
    CHECK(gateway.receiveAll().size() == 2U);

    network.close();
}

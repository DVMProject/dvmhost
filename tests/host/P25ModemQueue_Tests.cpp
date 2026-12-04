// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Test Suite
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 */
#include "host/modem/Modem.h"
#include "common/p25/dfsi/DFSIDefines.h"
#include "host/modem/ModemV24.h"
#include <deque>
#include <memory>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_test_macros.hpp>
#include <array>

// ---------------------------------------------------------------------------
//  Class Declaration
// ---------------------------------------------------------------------------

/** @brief Inert owned modem transport for queue tests. @ingroup modem */
class QueueTestPort final : public modem::port::IModemPort {
public:
    std::deque<uint8_t> incoming; //!< Pending modem wire bytes.
    uint32_t maxRead = 2000U; //!< Maximum bytes returned per read.
    bool failRead = false; //!< Fail the next read to simulate a transport error.
    /** @brief Opens the test transport. @return True. */
    bool open() override { return true; }
    /** @brief Reads pending wire bytes. @param[out] buffer Output bytes. @param length Requested size. @return Byte count or -1 on error. */
    int read(uint8_t* buffer, uint32_t length) override
    {
        if (failRead) {
            failRead = false;
            return -1;
        }
        uint32_t count = 0U;
        while (count < maxRead && count < length && !incoming.empty()) {
            buffer[count++] = incoming.front();
            incoming.pop_front();
        }
        return count;
    }
    /** @brief Accepts writes. @param buffer Input bytes. @param length Input size. @return Accepted size. */
    int write(const uint8_t* buffer, uint32_t length) override { return length; }
    /** @brief Closes the test transport. */
    void close() override { }
};

// ---------------------------------------------------------------------------
//  Class Declaration
// ---------------------------------------------------------------------------

/** @brief Exposes raw queue input for malformed-record tests. @ingroup modem */
class QueueTestModem final : public modem::Modem {
public:
    /** @brief Creates a modem owning an inert port and a 512-byte queue. */
    QueueTestModem() : Modem(new QueueTestPort(), false, false, false, false, false, false,
        0U, 0U, 0U, 512U, 512U, 512U, true, true, false, false, false, false)
    {
        setModeParams(false, true, false);
    }
    /** @brief Returns the owned test port. @return Non-owning transport reference. */
    QueueTestPort& port() { return *static_cast<QueueTestPort*>(m_port); }
    /** @brief Advances wire parsing. @return Parser result. */
    modem::RESP_TYPE_DVM receive() { return getResponse(); }
    /** @brief Returns the parsed long-frame flag. @return True for a long frame. */
    bool isLong() const { return m_rspDoubleLength; }
    /** @brief Returns the parsed bytes. @return Non-owning receive buffer. */
    const uint8_t* response() const { return m_buffer; }
    /** @brief Prints the last parsed response with modem debug output enabled. */
    void debugResponse()
    {
        m_displayModemDebugMessages = true;
        printDebug(m_buffer, m_length);
    }
    /** @brief Appends raw queue bytes. @param data Input bytes. @param length Byte count. */
    void append(const uint8_t* data, uint32_t length) { REQUIRE(m_rxP25Queue.addData(data, length)); }
};

TEST_CASE("P25 modem queue preserves lost and data record boundaries", "[p25][modem][queue]")
{
    QueueTestModem modem;
    std::array<uint8_t, 216U> payload{};
    payload.fill(0xA5U);
    const uint8_t lost[] = {0x00U, 0x01U, modem::TAG_LOST};
    std::array<uint8_t, 512U> output{};
    for (unsigned int i = 0U; i < 10U; ++i) {
        modem.injectP25Frame(payload.data(), payload.size());
        modem.append(lost, sizeof(lost));
        REQUIRE(modem.peekP25FrameLength() == 218U);
        REQUIRE(modem.readP25Frame(output.data()) == 218U);
        REQUIRE(output[0U] == modem::TAG_DATA);
        REQUIRE(output[1U] == 0x01U);
        for (unsigned int j = 0U; j < payload.size(); ++j)
            REQUIRE(output[j + 2U] == payload[j]);
        REQUIRE(modem.peekP25FrameLength() == 1U);
        REQUIRE(modem.readP25Frame(output.data()) == 1U);
        REQUIRE(output[0U] == modem::TAG_LOST);
        REQUIRE(modem.peekP25FrameLength() == 0U);
    }
}

TEST_CASE("P25 modem queue waits for complete records and rejects impossible lengths", "[p25][modem][queue]")
{
    QueueTestModem modem;
    std::array<uint8_t, 512U> output{};
    const uint8_t prefix[] = {0x00U, 0x02U};
    modem.append(prefix, 1U);
    REQUIRE(modem.peekP25FrameLength() == 0U);
    modem.append(prefix + 1U, 1U);
    REQUIRE(modem.readP25Frame(output.data()) == 0U);
    const uint8_t payload[] = {modem::TAG_DATA, 0x01U};
    modem.append(payload, 1U);
    REQUIRE(modem.peekP25FrameLength() == 0U);
    REQUIRE(modem.readP25Frame(output.data()) == 0U);
    modem.append(payload + 1U, 1U);
    REQUIRE(modem.readP25Frame(output.data()) == 2U);
    for (const auto invalid : {std::array<uint8_t, 2U>{0U, 0U}, std::array<uint8_t, 2U>{0xFFU, 0xFFU}}) {
        modem.append(invalid.data(), invalid.size());
        REQUIRE(modem.peekP25FrameLength() == 0U);
        REQUIRE(modem.readP25Frame(output.data()) == 0U);
    }
}

TEST_CASE("P25 lost wire notifications retain queue framing on native and V24 modems", "[p25][modem][queue]")
{
    const bool v24 = GENERATE(false, true);
    auto* port = new QueueTestPort();
    std::unique_ptr<modem::Modem> device;
    if (v24)
        device = std::make_unique<modem::ModemV24>(port, false, 512U, 512U, false, 0U, false, false, false, false);
    else
        device = std::make_unique<modem::Modem>(port, false, false, false, false, false, false,
            0U, 0U, 0U, 512U, 512U, 512U, true, true, false, false, false, false);
    device->setModeParams(false, true, false);
    const uint8_t frame[] = {0xA5U};
    device->injectP25Frame(frame, sizeof(frame));
    for (unsigned int i = 0U; i < 2U; ++i) {
        port->incoming = {modem::DVM_SHORT_FRAME_START, 3U, modem::CMD_P25_LOST};
        device->clock(1U);
        REQUIRE(port->incoming.empty());
    }
    device->injectP25Frame(frame, sizeof(frame));
    std::array<uint8_t, 512U> output{};
    REQUIRE(device->readP25Frame(output.data()) == 3U);
    REQUIRE(output[2U] == 0xA5U);
    for (unsigned int i = 0U; i < 2U; ++i) {
        REQUIRE(device->peekP25FrameLength() == 1U);
        REQUIRE(device->readP25Frame(output.data()) == 1U);
        REQUIRE(output[0U] == modem::TAG_LOST);
    }
    REQUIRE(device->readP25Frame(output.data()) == 3U);
    REQUIRE(output[2U] == 0xA5U);
    REQUIRE(device->peekP25FrameLength() == 0U);
}

TEST_CASE("P25 injected records honor length width and queue capacity", "[p25][modem][queue]")
{
    QueueTestModem modem;
    std::array<uint8_t, 512U> payload{};
    std::array<uint8_t, 512U> output{};
    payload.fill(0x5AU);
    modem.injectP25Frame(payload.data(), 507U);
    REQUIRE(modem.peekP25FrameLength() == 509U);
    REQUIRE(modem.readP25Frame(output.data()) == 509U);
    REQUIRE(output[508U] == 0x5AU);
    modem.injectP25Frame(payload.data(), 508U);
    REQUIRE(modem.peekP25FrameLength() == 0U);
    modem.injectP25Frame(payload.data(), 216U);
    modem.injectP25Frame(payload.data(), 216U);
    modem.injectP25Frame(payload.data(), 216U);
    REQUIRE(modem.peekP25FrameLength() == 0U);
    modem.injectP25Frame(payload.data(), 216U);
    REQUIRE(modem.readP25Frame(output.data()) == 218U);
}

TEST_CASE("Modem parser preserves long framing across transport gaps", "[modem][transport]")
{
    const unsigned int split = GENERATE(1U, 2U, 3U, 4U, 5U, 219U);
    QueueTestModem device;
    std::array<uint8_t, 220U> wire{};
    wire.fill(0xA5U);
    wire[0U] = modem::DVM_LONG_FRAME_START;
    wire[1U] = 0x00U;
    wire[2U] = wire.size();
    wire[3U] = modem::CMD_P25_DATA;
    device.port().incoming.insert(device.port().incoming.end(), wire.begin(), wire.begin() + split);
    device.clock(1U);
    REQUIRE(device.peekP25FrameLength() == 0U);
    device.port().maxRead = 1U;
    device.port().incoming.insert(device.port().incoming.end(), wire.begin() + split, wire.end());
    device.clock(1U);
    REQUIRE(device.port().incoming.empty());
    REQUIRE(device.peekP25FrameLength() == 217U);
    std::array<uint8_t, 512U> output{};
    REQUIRE(device.readP25Frame(output.data()) == 217U);
    REQUIRE(output[0U] == modem::TAG_DATA);
    for (unsigned int i = 1U; i < 217U; ++i)
        REQUIRE(output[i] == 0xA5U);
    REQUIRE(device.peekP25FrameLength() == 0U);
}

TEST_CASE("Modem parser bounds declared lengths and recovers at the next frame", "[modem][transport]")
{
    const uint16_t length = GENERATE(0U, 1U, 2U, 3U, 2001U, 65535U);
    QueueTestModem device;
    device.port().incoming = {modem::DVM_LONG_FRAME_START, uint8_t(length >> 8U), uint8_t(length)};
    REQUIRE(device.receive() == modem::RTM_ERROR);
    device.port().incoming = {modem::DVM_SHORT_FRAME_START, 3U, modem::CMD_P25_LOST};
    device.clock(1U);
    REQUIRE(device.peekP25FrameLength() == 1U);
    std::array<uint8_t, 512U> output{};
    REQUIRE(device.readP25Frame(output.data()) == 1U);
    REQUIRE(output[0U] == modem::TAG_LOST);
}

TEST_CASE("Modem parser rejects short headers without consuming the next command", "[modem][transport]")
{
    const uint8_t length = GENERATE(0U, 1U, 2U, 250U, 255U);
    QueueTestModem device;
    device.port().incoming = {modem::DVM_SHORT_FRAME_START, length,
        modem::DVM_SHORT_FRAME_START, 3U, modem::CMD_P25_LOST};
    REQUIRE(device.receive() == modem::RTM_ERROR);
    device.clock(1U);
    REQUIRE(device.peekP25FrameLength() == 1U);
}

TEST_CASE("Modem parser accepts buffer limit and recovers from transport errors", "[modem][transport]")
{
    QueueTestModem device;
    std::array<uint8_t, modem::BUFFER_LENGTH> wire{};
    wire.fill(0xA5U);
    wire[0U] = modem::DVM_LONG_FRAME_START;
    SET_UINT16(wire.size(), wire.data(), 1U);
    wire[3U] = modem::CMD_DEBUG_DUMP;
    device.port().maxRead = 7U;
    device.port().incoming.insert(device.port().incoming.end(), wire.begin(), wire.end());
    REQUIRE(device.receive() == modem::RTM_OK);
    REQUIRE(device.isLong());
    REQUIRE(std::equal(wire.begin(), wire.end(), device.response()));
    device.port().incoming = {modem::DVM_SHORT_FRAME_START, 3U, modem::CMD_P25_LOST};
    device.port().failRead = true;
    REQUIRE(device.receive() == modem::RTM_ERROR);
    device.clock(1U);
    REQUIRE_FALSE(device.isLong());
    REQUIRE(device.peekP25FrameLength() == 1U);
}

TEST_CASE("Native and V24 modem status rejects truncation before updating state", "[modem][transport]")
{
    const bool v24 = GENERATE(false, true);
    auto* port = new QueueTestPort();
    std::unique_ptr<modem::Modem> device;
    if (v24)
        device = std::make_unique<modem::ModemV24>(port, false, 512U, 512U, false, 0U, false, false, false, false);
    else
        device = std::make_unique<modem::Modem>(port, false, false, false, false, false, false,
            0U, 0U, 0U, 512U, 512U, 512U, true, true, false, false, false, false);
    port->incoming = {modem::DVM_SHORT_FRAME_START, 12U, modem::CMD_GET_STATUS,
        0x08U, 0U, 0x10U, 0U, 0U, 0U, 0U, 1U, 0U};
    device->clock(1U);
    REQUIRE(device->hasLockout());
    port->incoming = {modem::DVM_SHORT_FRAME_START, 6U, modem::CMD_GET_STATUS, 0U, 0U, 0U};
    device->clock(1U);
    REQUIRE(device->hasLockout());
    port->incoming = {modem::DVM_SHORT_FRAME_START, 3U, modem::CMD_NAK};
    device->clock(1U);
    REQUIRE(device->hasLockout());
    port->incoming = {modem::DVM_LONG_FRAME_START, 0U, 12U, modem::CMD_GET_STATUS,
        0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U};
    device->clock(1U);
    REQUIRE(device->hasLockout());
    port->incoming = {modem::DVM_SHORT_FRAME_START, 12U, modem::CMD_GET_STATUS,
        0x08U, 0U, 0U, 0U, 0U, 0U, 0U, 1U, 0U};
    device->clock(1U);
    REQUIRE_FALSE(device->hasLockout());
}

TEST_CASE("Modem debug output handles truncated arguments and large dumps", "[modem][transport]")
{
    QueueTestModem device;
    for (uint8_t command : {modem::CMD_DEBUG2, modem::CMD_DEBUG3, modem::CMD_DEBUG4, modem::CMD_DEBUG5}) {
        device.port().incoming = {modem::DVM_SHORT_FRAME_START, 3U, command};
        REQUIRE(device.receive() == modem::RTM_OK);
        device.debugResponse();
    }
    std::array<uint8_t, 600U> wire{};
    wire[0U] = modem::DVM_LONG_FRAME_START;
    SET_UINT16(wire.size(), wire.data(), 1U);
    wire[3U] = modem::CMD_DEBUG_DUMP;
    device.port().incoming.insert(device.port().incoming.end(), wire.begin(), wire.end());
    REQUIRE(device.receive() == modem::RTM_OK);
    device.debugResponse();
    REQUIRE(device.port().incoming.empty());
}

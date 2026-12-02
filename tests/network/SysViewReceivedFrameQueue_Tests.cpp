// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Test Suite
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES FROM THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Bryan Biedenkapp, N2PLL
 *
 */
#include "sysview/network/ReceivedFrameQueue.h"
#include "common/network/Network.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstring>

using namespace network;

// ---------------------------------------------------------------------------
//  Class Declaration
// ---------------------------------------------------------------------------

/**
 * @brief Exercises accepted protocol frames without a live UDP endpoint.
 * @ingroup network_core
 */
class SysViewMetadataNetwork : public Network {
public:
    ReceivedFrameQueue frames; //!< Frames consumed by the metadata hook.
    bool capture = true;       //!< False selects the unchanged legacy receive queue.

    /** @brief Inherits the Network connection constructors. */
    using Network::Network;

    /**
     * @brief Delivers a transport frame through the actual protocol handler.
     * @param subFunction Protocol subfunction.
     * @param[in] data Payload bytes.
     * @param length Payload length in bytes.
     * @param streamId Transport stream ID.
     * @param ssrc Transport origin, distinct from destination peer 7778.
     */
    void deliver(uint8_t subFunction, const uint8_t* data, uint32_t length, uint32_t streamId, uint32_t ssrc)
    {
        m_enabled = true;
        m_promiscuousPeer = true;
        m_status = NET_STAT_RUNNING;
        frame::RTPFNEHeader fneHeader;
        fneHeader.setFunction(NET_FUNC::PROTOCOL);
        fneHeader.setSubFunction(static_cast<NET_SUBFUNC::ENUM>(subFunction));
        fneHeader.setPeerId(7778U);
        fneHeader.setStreamId(streamId);
        frame::RTPHeader rtpHeader;
        rtpHeader.setSSRC(ssrc);
        PacketHandler::protocol(this, 7778U, streamId, 0U, fneHeader, rtpHeader, data, length);
    }

protected:
    /**
     * @brief Captures transport metadata after normal protocol acceptance.
     * @param subFunction Protocol subfunction (unused).
     * @param[in] data Accepted payload.
     * @param length Payload length in bytes.
     * @param streamId Frame stream ID.
     * @param ssrc Forwarded origin.
     * @returns bool True when captured, false for legacy queue handling.
     */
    bool queueProtocolFrame(uint8_t subFunction, const uint8_t* data, uint32_t length,
        uint32_t streamId, uint32_t ssrc) override
    {
        if (!capture)
            return false;
        return frames.enqueue(data, length, streamId, ssrc);
    }
};

TEST_CASE("Protocol reception preserves SSRC rather than destination peer ID", "[network][sysview]")
{
    SysViewMetadataNetwork network("127.0.0.1", 62031U, 0U, 7778U, "test", true, false,
        true, true, true, true, true, true, false, false, false, false);
    const std::array<std::pair<uint8_t, uint32_t>, 4U> protocols{{
        {NET_SUBFUNC::PROTOCOL_SUBFUNC_DMR, DMR_PACKET_LENGTH + PACKET_PAD},
        {NET_SUBFUNC::PROTOCOL_SUBFUNC_P25, P25_LDU1_PACKET_LENGTH + PACKET_PAD},
        {NET_SUBFUNC::PROTOCOL_SUBFUNC_NXDN, NXDN_PACKET_LENGTH + PACKET_PAD},
        {NET_SUBFUNC::PROTOCOL_SUBFUNC_ANALOG, ANALOG_PACKET_LENGTH + PACKET_PAD}
    }};
    std::array<uint8_t, 512U> payload{};
    for (const auto& protocol : protocols) {
        network.deliver(protocol.first, payload.data(), protocol.second, 101U, 6002900U);
        network.deliver(protocol.first, payload.data(), protocol.second, 202U, 9800100U);
        bool received = false;
        uint32_t length = 0U;
        uint32_t streamId = 0U;
        uint32_t peerId = 0U;
        REQUIRE(network.frames.read(received, length, streamId, peerId) != nullptr);
        REQUIRE(length == protocol.second);
        REQUIRE(streamId == 101U);
        REQUIRE(peerId == 6002900U);
        REQUIRE(network.frames.read(received, length, streamId, peerId) != nullptr);
        REQUIRE(streamId == 202U);
        REQUIRE(peerId == 9800100U);
    }

    network.capture = false;
    network.deliver(NET_SUBFUNC::PROTOCOL_SUBFUNC_DMR, payload.data(), DMR_PACKET_LENGTH + PACKET_PAD, 303U, 123U);
    bool received = false;
    uint32_t length = 0U;
    auto data = network.readDMR(received, length);
    REQUIRE(received);
    REQUIRE(length == DMR_PACKET_LENGTH + PACKET_PAD);
    REQUIRE(::memcmp(data.get(), payload.data(), length) == 0);
}

TEST_CASE("SysView preserves each queued payload's origin and stream", "[network][sysview]")
{
    ReceivedFrameQueue queue;
    std::array<uint8_t, 4U> first{{0x01U, 0x02U, 0x03U, 0x04U}};
    const std::array<uint8_t, 4U> second{{0x10U, 0x20U, 0x30U, 0x40U}};
    REQUIRE(queue.enqueue(first.data(), first.size(), 101U, 6002900U));
    REQUIRE(queue.enqueue(second.data(), second.size(), 202U, 9800100U));
    first.fill(0xFFU); // the queue must own a copy, not the UDP receive buffer

    bool received = false;
    uint32_t length = 0U;
    uint32_t streamId = 0U;
    uint32_t peerId = 0U;
    auto data = queue.read(received, length, streamId, peerId);
    REQUIRE(received);
    REQUIRE(length == 4U);
    REQUIRE(streamId == 101U);
    REQUIRE(peerId == 6002900U);
    REQUIRE(data[0U] == 0x01U);
    REQUIRE(data[3U] == 0x04U);

    data = queue.read(received, length, streamId, peerId);
    REQUIRE(received);
    REQUIRE(streamId == 202U);
    REQUIRE(peerId == 9800100U);
    REQUIRE(::memcmp(data.get(), second.data(), second.size()) == 0);

    data = queue.read(received, length, streamId, peerId);
    REQUIRE_FALSE(received);
    REQUIRE(data == nullptr);
    REQUIRE(length == 0U);
    REQUIRE(streamId == 0U);
    REQUIRE(peerId == 0U);
}

TEST_CASE("SysView keeps unknown origins and repeated stream IDs distinct", "[network][sysview]")
{
    ReceivedFrameQueue queue;
    const uint8_t byte = 0x12U;
    REQUIRE(queue.enqueue(&byte, 1U, 99U, 0U));
    REQUIRE(queue.enqueue(&byte, 1U, 99U, 123U));
    bool received = false;
    uint32_t length = 0U;
    uint32_t streamId = 0U;
    uint32_t peerId = 0U;
    REQUIRE(queue.read(received, length, streamId, peerId) != nullptr);
    REQUIRE(peerId == 0U);
    REQUIRE(streamId == 99U);
    REQUIRE(queue.read(received, length, streamId, peerId) != nullptr);
    REQUIRE(peerId == 123U);
    REQUIRE(streamId == 99U);
}

TEST_CASE("SysView queue rejects invalid and excess frames without shifting metadata", "[network][sysview]")
{
    ReceivedFrameQueue queue;
    const uint8_t byte = 0x12U;
    REQUIRE_FALSE(queue.enqueue(nullptr, 1U, 1U, 1U));
    REQUIRE_FALSE(queue.enqueue(&byte, 0U, 1U, 1U));
    REQUIRE_FALSE(queue.enqueue(&byte, DATA_PACKET_LENGTH + 1U, 1U, 1U));
    for (uint32_t index = 0U; index < SYSVIEW_MAX_RECEIVED_FRAMES; ++index)
        REQUIRE(queue.enqueue(&byte, 1U, index + 1U, index + 100U));
    REQUIRE_FALSE(queue.enqueue(&byte, 1U, 999U, 999U));

    bool received = false;
    uint32_t length = 0U;
    uint32_t streamId = 0U;
    uint32_t peerId = 0U;
    for (uint32_t index = 0U; index < SYSVIEW_MAX_RECEIVED_FRAMES; ++index) {
        auto data = queue.read(received, length, streamId, peerId);
        REQUIRE(received);
        REQUIRE(data[0U] == byte);
        REQUIRE(streamId == index + 1U);
        REQUIRE(peerId == index + 100U);
    }
    REQUIRE(queue.enqueue(&byte, 1U, 321U, 654U));
    REQUIRE(queue.read(received, length, streamId, peerId) != nullptr);
    REQUIRE(streamId == 321U);
    REQUIRE(peerId == 654U);
}

TEST_CASE("SysView queue retains maximum length payloads", "[network][sysview]")
{
    ReceivedFrameQueue queue;
    std::array<uint8_t, DATA_PACKET_LENGTH> payload{};
    payload.back() = 0xA5U;
    REQUIRE(queue.enqueue(payload.data(), payload.size(), 123U, 456U));
    bool received = false;
    uint32_t length = 0U;
    uint32_t streamId = 0U;
    uint32_t peerId = 0U;
    auto data = queue.read(received, length, streamId, peerId);
    REQUIRE(received);
    REQUIRE(length == payload.size());
    REQUIRE(data[length - 1U] == 0xA5U);
}

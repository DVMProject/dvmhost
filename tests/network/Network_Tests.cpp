// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Test Suite
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES FROM THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Bryan Biedenkapp, N2PLL
 *
 */
#include "Defines.h"
#include "common/Log.h"
#include "common/network/FrameQueue.h"
#include "common/network/Network.h"
#include "common/network/RTPFNEHeader.h"
#include "common/network/RTPHeader.h"
#include "common/network/udp/Socket.h"
#include "host/modem/Modem.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include <utility>

using namespace network;
using namespace network::frame;
using namespace network::udp;

// ---------------------------------------------------------------------------
//  Class Declaration
// ---------------------------------------------------------------------------

/**
 * @brief TestableNetwork is a subclass of Network that exposes internal state for testing purposes. It allows
 * direct manipulation of the network status, activity transfer flags, and diagnostic transfer flags. This class
 */
class TestableNetwork : public Network {
public:
    using Network::Network;

    /**
     * @brief Sets the network connection status for testing purposes.
     * @param status The NET_CONN_STATUS value to set.
     */
    void setStatusForTest(NET_CONN_STATUS status) { m_status = status; }
    /**
     * @brief Gets the current network connection status for testing purposes.
     * @returns NET_CONN_STATUS The current network connection status.
     */
    NET_CONN_STATUS getStatusForTest() const { return m_status; }

    /**
     * @brief Sets the allow activity transfer flag for testing purposes.
     * @param enabled True to enable activity transfer, false to disable.
     */
    void setAllowActivityTransferForTest(bool enabled) { m_allowActivityTransfer = enabled; }
    /**
     * @brief Sets the allow diagnostic transfer flag for testing purposes.
     * @param enabled True to enable diagnostic transfer, false to disable.
     */
    void setAllowDiagnosticTransferForTest(bool enabled) { m_allowDiagnosticTransfer = enabled; }
    /**
     * @brief Gets the allow activity transfer flag for testing purposes.
     * @returns bool True if activity transfer is allowed, false otherwise.
     */
    bool getAllowActivityTransferForTest() const { return m_allowActivityTransfer; }
    /**
     * @brief Gets the allow diagnostic transfer flag for testing purposes.
     * @returns bool True if diagnostic transfer is allowed, false otherwise.
     */
    bool getAllowDiagnosticTransferForTest() const { return m_allowDiagnosticTransfer; }

    /**
     * @brief Gets the duplicate connection flag for testing purposes.
     * @returns bool True if a duplicate connection has been flagged, false otherwise.
     */
    bool hasDuplicateConnFlagForTest() const { return m_flaggedDuplicateConn; }
    /**
     * @brief Gets the maximum retry count for testing purposes.
     * @returns uint8_t The maximum retry count.
     */
    uint8_t getMaxRetryCountForTest() const { return m_maxRetryCount; }
    /**
     * @brief Gets the current retry count for testing purposes.
     * @returns uint8_t The current retry count.
     */
    uint32_t getRemotePeerIdForTest() const { return m_remotePeerId; }

    /**
     * @brief Checks if the network is ready to attempt a connection based on the retry timer.
     * @returns bool True if ready to attempt, false otherwise.
     */
    bool readyToAttempt() const { return m_retryTimer.isRunning() && m_retryTimer.hasExpired(); }
    /**
     * @brief Gets the retry timeout in seconds.
     * @returns uint32_t The retry timeout in seconds.
     */
    uint32_t retrySeconds() const { return m_retryTimer.getTimeout(); }
    /**
     * @brief Advances the retry timer by the specified number of milliseconds.
     * @param ms The number of milliseconds to advance the retry timer.
     */
    void retryClock(uint32_t ms) { m_retryTimer.clock(ms); }
};

// ---------------------------------------------------------------------------
//  Global Functions
// ---------------------------------------------------------------------------
namespace {

/**
 * @brief Reserve a UDP port on the loopback interface for testing.
 * @returns uint16_t Reserved UDP port number, or 0 if reservation failed.
 */
static uint16_t reserveLoopbackPort()
{
#if defined(_WIN32)
    SOCKET fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd == INVALID_SOCKET)
        return 0U;
#else
    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return 0U;
#endif // defined(_WIN32)

    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(0U);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
#if defined(_WIN32)
        ::closesocket(fd);
#else
        ::close(fd);
#endif // defined(_WIN32)
        return 0U;
    }

    socklen_t addrLen = sizeof(address);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &addrLen) < 0) {
#if defined(_WIN32)
        ::closesocket(fd);
#else
        ::close(fd);
#endif // defined(_WIN32)
        return 0U;
    }

#if defined(_WIN32)
    ::closesocket(fd);
#else
    ::close(fd);
#endif // defined(_WIN32)

    return ntohs(address.sin_port);
}

/**
 * @brief Wait for a frame message to be received on the specified FrameQueue.
 * @param queue Reference to the FrameQueue to read from.
 * @param[out] out String to store the received message.
 * @param[out] rtpHeader RTPHeader to store the received RTP header.
 * @param[out] fneHeader RTPFNEHeader to store the received FNE header.
 * @returns bool True if a message was received, otherwise false.
 */
static bool waitForFrameMessage(FrameQueue& queue, std::string& out, RTPHeader& rtpHeader, RTPFNEHeader& fneHeader)
{
    for (uint32_t attempt = 0U; attempt < 100U; attempt++) {
        int messageLength = -1;
        sockaddr_storage source = {};
        uint32_t sourceLen = 0U;
        UInt8Array message = queue.read(messageLength, source, sourceLen, &rtpHeader, &fneHeader);
        if (message != nullptr && messageLength > 0) {
            out.assign(reinterpret_cast<char*>(message.get()), (size_t)messageLength);
            return true;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    return false;
}

/**
 * @brief Send a frame message to the specified destination using the FrameQueue.
 * @param senderQueue Reference to the FrameQueue to send from.
 * @param destination sockaddr_storage containing the destination address.
 * @param destinationLen Length of the destination address.
 * @param payload Vector containing the message payload to send.
 * @param opcode OpcodePair containing the function and sub-function.
 * @param streamId Stream ID for the message.
 * @param peerId Peer ID for the message.
 * @param ssrc SSRC for the RTP header.
 * @param sequence Sequence number for the RTP header.
 * @returns bool True if the message was sent successfully, otherwise false.
 */
static bool sendLoopbackFrame(FrameQueue& senderQueue, sockaddr_storage& destination, uint32_t destinationLen,
    const std::vector<uint8_t>& payload, FrameQueue::OpcodePair opcode, uint32_t streamId, uint32_t peerId,
    uint32_t ssrc, uint16_t sequence)
{
    return senderQueue.write(payload.data(), (uint32_t)payload.size(), streamId, peerId, ssrc, opcode, sequence,
        destination, destinationLen);
}

/**
 * @brief Complete the handshake process for the TestableNetwork instance.
 * @param network Reference to the TestableNetwork instance.
 * @param masterReceiverQueue Reference to the FrameQueue for receiving messages from the master.
 * @param masterSenderQueue Reference to the FrameQueue for sending messages to the master.
 * @param networkDestination sockaddr_storage containing the destination address for the network.
 * @param networkDestinationLen Length of the destination address.
 * @param peerId Peer ID for the network.
 */
static void completeHandshake(TestableNetwork& network, FrameQueue& masterReceiverQueue, FrameQueue& masterSenderQueue,
    sockaddr_storage& networkDestination, uint32_t networkDestinationLen, uint32_t peerId)
{
    network.clock(11000U);

    std::string loginPayload;
    RTPHeader loginRtp;
    RTPFNEHeader loginFne;
    REQUIRE(waitForFrameMessage(masterReceiverQueue, loginPayload, loginRtp, loginFne));
    REQUIRE(loginFne.getFunction() == NET_FUNC::RPTL);

    std::array<uint8_t, 10U> saltPayload = {};
    ::memcpy(saltPayload.data() + 6U, "ABCD", 4U);
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, std::vector<uint8_t>(saltPayload.begin(), saltPayload.end()),
        { NET_FUNC::ACK, NET_SUBFUNC::NOP }, loginFne.getStreamId(), peerId, peerId, 0U));

    network.clock(1000U);

    std::string authPayload;
    RTPHeader authRtp;
    RTPFNEHeader authFne;
    REQUIRE(waitForFrameMessage(masterReceiverQueue, authPayload, authRtp, authFne));
    REQUIRE(authFne.getFunction() == NET_FUNC::RPTK);

    std::array<uint8_t, 8U> ackPayload = {};
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, std::vector<uint8_t>(ackPayload.begin(), ackPayload.end()),
        { NET_FUNC::ACK, NET_SUBFUNC::NOP }, authFne.getStreamId(), peerId, peerId, 0U));

    network.clock(1000U);

    std::string configPayload;
    RTPHeader configRtp;
    RTPFNEHeader configFne;
    REQUIRE(waitForFrameMessage(masterReceiverQueue, configPayload, configRtp, configFne));
    REQUIRE(configFne.getFunction() == NET_FUNC::RPTC);

    std::array<uint8_t, 8U> configAckPayload = { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x80U, 0x00U };
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, std::vector<uint8_t>(configAckPayload.begin(), configAckPayload.end()),
        { NET_FUNC::ACK, NET_SUBFUNC::NOP }, configFne.getStreamId(), peerId, peerId, 0U));

    network.clock(1000U);
}

} // namespace

TEST_CASE("Network performs a full loopback login handshake", "[network][loopback]")
{
    const uint16_t masterPort = reserveLoopbackPort();
    REQUIRE(masterPort != 0U);

    const uint16_t localPort = reserveLoopbackPort();
    REQUIRE(localPort != 0U);

    Socket masterReceiver("127.0.0.1", masterPort);
    REQUIRE(masterReceiver.open(AF_INET));

    FrameQueue masterReceiverQueue(&masterReceiver, 0x1234U, false);
    FrameQueue masterSenderQueue(&masterReceiver, 0x5678U, false);

    sockaddr_storage networkDestination = {};
    uint32_t networkDestinationLen = 0U;
    REQUIRE(Socket::lookup("127.0.0.1", localPort, networkDestination, networkDestinationLen) == 0);

    Network network("127.0.0.1", masterPort, localPort, 4242U, "loopback-password", true, false, true, true, true, true, true, true, true, true, false, false);
    network.enable(true);
    REQUIRE(network.open());

    bool connected = false;
    bool aliasRequestWritten = false;
    network.setPeerConnectedCallback([&network, &connected, &aliasRequestWritten]() {
        connected = true;
        aliasRequestWritten = network.writeRadioAliasSyncRequest();
    });

    network.clock(11000U);

    std::string loginPayload;
    RTPHeader loginRtp;
    RTPFNEHeader loginFne;
    REQUIRE(waitForFrameMessage(masterReceiverQueue, loginPayload, loginRtp, loginFne));
    REQUIRE(loginFne.getFunction() == NET_FUNC::RPTL);
    REQUIRE(loginPayload.size() == 8U);
    REQUIRE(std::string(loginPayload.begin(), loginPayload.begin() + 4U) == TAG_REPEATER_LOGIN);

    std::array<uint8_t, 10U> saltPayload = {};
    ::memcpy(saltPayload.data() + 6U, "ABCD", 4U);

    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, std::vector<uint8_t>(saltPayload.begin(), saltPayload.end()),
        { NET_FUNC::ACK, NET_SUBFUNC::NOP }, loginFne.getStreamId(), 4242U, 4242U, 0U));

    network.clock(1000U);

    std::string authPayload;
    RTPHeader authRtp;
    RTPFNEHeader authFne;
    REQUIRE(waitForFrameMessage(masterReceiverQueue, authPayload, authRtp, authFne));
    REQUIRE(authFne.getFunction() == NET_FUNC::RPTK);
    REQUIRE(authPayload.size() == 40U);
    REQUIRE(std::string(authPayload.begin(), authPayload.begin() + 4U) == TAG_REPEATER_AUTH);

    std::array<uint8_t, 8U> ackPayload = {};
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, std::vector<uint8_t>(ackPayload.begin(), ackPayload.end()),
        { NET_FUNC::ACK, NET_SUBFUNC::NOP }, authFne.getStreamId(), 4242U, 4242U, 0U));

    network.clock(1000U);

    std::string configPayload;
    RTPHeader configRtp;
    RTPFNEHeader configFne;
    REQUIRE(waitForFrameMessage(masterReceiverQueue, configPayload, configRtp, configFne));
    REQUIRE(configFne.getFunction() == NET_FUNC::RPTC);
    REQUIRE(configPayload.size() >= 8U);
    REQUIRE(std::string(configPayload.begin(), configPayload.begin() + 4U) == TAG_REPEATER_CONFIG);

    std::array<uint8_t, 8U> configAckPayload = { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x80U, 0x00U };
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, std::vector<uint8_t>(configAckPayload.begin(), configAckPayload.end()),
        { NET_FUNC::ACK, NET_SUBFUNC::NOP }, configFne.getStreamId(), 4242U, 4242U, 0U));

    network.clock(1000U);
    REQUIRE(connected);
    REQUIRE(aliasRequestWritten);

    masterReceiver.close();
}

TEST_CASE("Network stores loopback DMR protocol frames into the receive ring buffer", "[network][loopback]")
{
    const uint16_t masterPort = reserveLoopbackPort();
    REQUIRE(masterPort != 0U);

    const uint16_t localPort = reserveLoopbackPort();
    REQUIRE(localPort != 0U);

    Socket masterReceiver("127.0.0.1", masterPort);
    REQUIRE(masterReceiver.open(AF_INET));

    FrameQueue masterReceiverQueue(&masterReceiver, 0x9ABCU, false);
    FrameQueue masterSenderQueue(&masterReceiver, 0xDEF0U, false);

    sockaddr_storage networkDestination = {};
    uint32_t networkDestinationLen = 0U;
    REQUIRE(Socket::lookup("127.0.0.1", localPort, networkDestination, networkDestinationLen) == 0);

    Network network("127.0.0.1", masterPort, localPort, 7777U, "loopback-password", true, false, true, false, false, false, true, true, true, true, false, false);
    network.enable(true);
    REQUIRE(network.open());

    network.resetDMR(1U);

    network.clock(11000U);

    std::string loginPayload;
    RTPHeader loginRtp;
    RTPFNEHeader loginFne;
    REQUIRE(waitForFrameMessage(masterReceiverQueue, loginPayload, loginRtp, loginFne));

    std::array<uint8_t, 10U> saltPayload = {};
    ::memcpy(saltPayload.data() + 6U, "ABCD", 4U);
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, std::vector<uint8_t>(saltPayload.begin(), saltPayload.end()),
        { NET_FUNC::ACK, NET_SUBFUNC::NOP }, loginFne.getStreamId(), 7777U, 7777U, 0U));

    network.clock(1000U);

    std::string authPayload;
    RTPHeader authRtp;
    RTPFNEHeader authFne;
    REQUIRE(waitForFrameMessage(masterReceiverQueue, authPayload, authRtp, authFne));

    std::array<uint8_t, 8U> ackPayload = {};
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, std::vector<uint8_t>(ackPayload.begin(), ackPayload.end()),
        { NET_FUNC::ACK, NET_SUBFUNC::NOP }, authFne.getStreamId(), 7777U, 7777U, 0U));

    network.clock(1000U);

    std::string configPayload;
    RTPHeader configRtp;
    RTPFNEHeader configFne;
    REQUIRE(waitForFrameMessage(masterReceiverQueue, configPayload, configRtp, configFne));

    std::array<uint8_t, 8U> configAckPayload = { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x80U, 0x00U };
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, std::vector<uint8_t>(configAckPayload.begin(), configAckPayload.end()),
        { NET_FUNC::ACK, NET_SUBFUNC::NOP }, configFne.getStreamId(), 7777U, 7777U, 0U));

    network.clock(1000U);

    std::vector<uint8_t> payload(DMR_PACKET_LENGTH + PACKET_PAD, 0x00U);
    ::memcpy(payload.data(), TAG_DMR_DATA, 4U);
    payload[4U] = 0x10U;       // DMR sequence number
    payload[15U] = 0x21U;      // Slot 1, data sync, Voice LC Header
    payload[20U] = 0x11U;      // Distinct CAI bytes for the round-trip check
    payload[21U] = 0x12U;
    payload[52U] = 0x13U;
    payload[53U] = 0x14U;      // BER
    payload[54U] = 0x15U;      // RSSI
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, payload,
        { NET_FUNC::PROTOCOL, NET_SUBFUNC::PROTOCOL_SUBFUNC_DMR }, 0x12345678U, 7777U, 7777U, 0x1234U));

    network.clock(0U);

    bool ret = false;
    uint32_t frameLength = 0U;
    UInt8Array decoded = network.readDMR(ret, frameLength);
    REQUIRE(ret);
    REQUIRE(frameLength == payload.size());
    REQUIRE(decoded != nullptr);
    REQUIRE(std::memcmp(decoded.get(), payload.data(), payload.size()) == 0);

    masterReceiver.close();
}

TEST_CASE("Network stores loopback NXDN protocol frames into the receive ring buffer", "[network][loopback][nxdn]")
{
    const uint16_t masterPort = reserveLoopbackPort();
    REQUIRE(masterPort != 0U);

    const uint16_t localPort = reserveLoopbackPort();
    REQUIRE(localPort != 0U);

    Socket masterReceiver("127.0.0.1", masterPort);
    REQUIRE(masterReceiver.open(AF_INET));

    FrameQueue masterReceiverQueue(&masterReceiver, 0x9ABDU, false);
    FrameQueue masterSenderQueue(&masterReceiver, 0xDEF1U, false);

    sockaddr_storage networkDestination = {};
    uint32_t networkDestinationLen = 0U;
    REQUIRE(Socket::lookup("127.0.0.1", localPort, networkDestination, networkDestinationLen) == 0);

    TestableNetwork network("127.0.0.1", masterPort, localPort, 7778U, "loopback-password", true, false, false, false, true, false, true, true, true, true, false, false);
    network.enable(true);
    REQUIRE(network.open());

    completeHandshake(network, masterReceiverQueue, masterSenderQueue, networkDestination, networkDestinationLen, 7778U);

    std::vector<uint8_t> payload(NXDN_PACKET_LENGTH + PACKET_PAD, 0x00U);
    ::memcpy(payload.data(), TAG_NXDN_DATA, 4U);
    payload[4U] = 0x20U;       // NXDN sequence number
    payload[24U] = 0x21U;      // Distinct CAI bytes for the round-trip check
    payload[25U] = 0x22U;
    payload[71U] = 0x23U;
    payload[72U] = 0x24U;      // BER
    payload[73U] = 0x25U;      // RSSI
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, payload,
        { NET_FUNC::PROTOCOL, NET_SUBFUNC::PROTOCOL_SUBFUNC_NXDN }, 0x23456789U, 7778U, 7778U, 0x2345U));

    network.clock(0U);

    bool ret = false;
    uint32_t frameLength = 0U;
    UInt8Array decoded = network.readNXDN(ret, frameLength);
    REQUIRE(ret);
    REQUIRE(frameLength == payload.size());
    REQUIRE(decoded != nullptr);
    REQUIRE(std::memcmp(decoded.get(), payload.data(), payload.size()) == 0);

    masterReceiver.close();
}

TEST_CASE("Network stores loopback P25 Phase 2 protocol frames into the receive ring buffer", "[network][loopback][p25][p2]")
{
    const uint16_t masterPort = reserveLoopbackPort();
    REQUIRE(masterPort != 0U);

    const uint16_t localPort = reserveLoopbackPort();
    REQUIRE(localPort != 0U);

    Socket masterReceiver("127.0.0.1", masterPort);
    REQUIRE(masterReceiver.open(AF_INET));

    FrameQueue masterReceiverQueue(&masterReceiver, 0x9ABEU, false);
    FrameQueue masterSenderQueue(&masterReceiver, 0xDEF2U, false);

    sockaddr_storage networkDestination = {};
    uint32_t networkDestinationLen = 0U;
    REQUIRE(Socket::lookup("127.0.0.1", localPort, networkDestination, networkDestinationLen) == 0);

    TestableNetwork network("127.0.0.1", masterPort, localPort, 7779U, "loopback-password", true, false, false, true, false, false, true, true, true, true, false, false);
    network.enable(true);
    REQUIRE(network.open());

    completeHandshake(network, masterReceiverQueue, masterSenderQueue, networkDestination, networkDestinationLen, 7779U);
    network.resetP25P2(2U);

    std::vector<uint8_t> payload(P25_P2_PACKET_LENGTH + PACKET_PAD, 0x00U);
    ::memcpy(payload.data(), TAG_P25_DATA, 4U);
    payload[4U] = 0x30U;       // MAC PDU opcode
    payload[19U] = 0x80U;      // Slot 2
    payload[20U] = 0x31U;      // Scrambler offset
    payload[21U] = 0x32U;
    payload[23U] = 0x40U;      // Header plus 40-byte Phase 2 frame
    payload[24U] = 0x33U;      // Distinct CAI bytes for the round-trip check
    payload[57U] = 0x34U;
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, payload,
        { NET_FUNC::PROTOCOL, NET_SUBFUNC::PROTOCOL_SUBFUNC_P25_P2 }, 0x3456789AU, 7779U, 7779U, 0x3456U));

    network.clock(0U);

    bool ret = false;
    uint32_t frameLength = 0U;
    UInt8Array decoded = network.readP25P2(ret, frameLength);
    REQUIRE(ret);
    REQUIRE(frameLength == payload.size());
    REQUIRE(decoded != nullptr);
    REQUIRE(std::memcmp(decoded.get(), payload.data(), payload.size()) == 0);

    masterReceiver.close();
}

TEST_CASE("Network stores loopback analog protocol frames into the receive ring buffer", "[analog][network][loopback]")
{
    const uint16_t masterPort = reserveLoopbackPort();
    REQUIRE(masterPort != 0U);

    const uint16_t localPort = reserveLoopbackPort();
    REQUIRE(localPort != 0U);

    Socket masterReceiver("127.0.0.1", masterPort);
    REQUIRE(masterReceiver.open(AF_INET));

    FrameQueue masterReceiverQueue(&masterReceiver, 0x9ABFU, false);
    FrameQueue masterSenderQueue(&masterReceiver, 0xDEF3U, false);

    sockaddr_storage networkDestination = {};
    uint32_t networkDestinationLen = 0U;
    REQUIRE(Socket::lookup("127.0.0.1", localPort, networkDestination, networkDestinationLen) == 0);

    TestableNetwork network("127.0.0.1", masterPort, localPort, 7780U, "loopback-password", true, false, false, false, false, true, true, true, true, true, false, false);
    network.enable(true);
    REQUIRE(network.open());

    completeHandshake(network, masterReceiverQueue, masterSenderQueue, networkDestination, networkDestinationLen, 7780U);
    network.resetAnalog();

    std::vector<uint8_t> payload(ANALOG_PACKET_LENGTH + PACKET_PAD, 0x00U);
    ::memcpy(payload.data(), TAG_ANALOG_DATA, 4U);
    payload[4U] = 0x40U;       // Analog sequence number
    payload[15U] = 0x01U;      // Audio frame type
    payload[20U] = 0x41U;      // Distinct PCM bytes for the round-trip check
    payload[21U] = 0x42U;
    payload[339U] = 0x43U;
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, payload,
        { NET_FUNC::PROTOCOL, NET_SUBFUNC::PROTOCOL_SUBFUNC_ANALOG }, 0x456789ABU, 7780U, 7780U, 0x4567U));

    network.clock(0U);

    bool ret = false;
    uint32_t frameLength = 0U;
    UInt8Array decoded = network.readAnalog(ret, frameLength);
    REQUIRE(ret);
    REQUIRE(frameLength == payload.size());
    REQUIRE(decoded != nullptr);
    REQUIRE(std::memcmp(decoded.get(), payload.data(), payload.size()) == 0);

    masterReceiver.close();
}

TEST_CASE("Network invokes loopback in-call callbacks for incoming control frames", "[network][loopback]")
{
    const uint16_t masterPort = reserveLoopbackPort();
    REQUIRE(masterPort != 0U);

    const uint16_t localPort = reserveLoopbackPort();
    REQUIRE(localPort != 0U);

    Socket masterReceiver("127.0.0.1", masterPort);
    REQUIRE(masterReceiver.open(AF_INET));

    FrameQueue masterReceiverQueue(&masterReceiver, 0xA1B2U, false);
    FrameQueue masterSenderQueue(&masterReceiver, 0xC3D4U, false);

    sockaddr_storage networkDestination = {};
    uint32_t networkDestinationLen = 0U;
    REQUIRE(Socket::lookup("127.0.0.1", localPort, networkDestination, networkDestinationLen) == 0);

    TestableNetwork network("127.0.0.1", masterPort, localPort, 6000U, "loopback-password", true, false, true, false, false, false, true, true, true, true, false, false);
    network.enable(true);
    REQUIRE(network.open());

    completeHandshake(network, masterReceiverQueue, masterSenderQueue, networkDestination, networkDestinationLen, 6000U);

    bool callbackFired = false;
    NET_ICC::ENUM lastCommand = NET_ICC::NOP;
    uint32_t lastDstId = 0U;
    uint8_t lastSlot = 0U;
    uint32_t lastPeerId = 0U;
    uint32_t lastSsrc = 0U;
    uint32_t lastStreamId = 0U;

    network.setDMRICCCallback([&](NET_ICC::ENUM command, uint32_t dstId, uint8_t slotNo, uint32_t peerId, uint32_t ssrc, uint32_t streamId) {
        callbackFired = true;
        lastCommand = command;
        lastDstId = dstId;
        lastSlot = slotNo;
        lastPeerId = peerId;
        lastSsrc = ssrc;
        lastStreamId = streamId;
    });

    std::vector<uint8_t> payload(15U, 0x00U);
    payload[10U] = static_cast<uint8_t>(NET_ICC::REJECT_TRAFFIC);
    payload[11U] = 0x0AU;
    payload[12U] = 0x0BU;
    payload[13U] = 0x0CU;
    payload[14U] = 0x02U;
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, payload,
        { NET_FUNC::INCALL_CTRL, NET_SUBFUNC::PROTOCOL_SUBFUNC_DMR }, 0x55AA55AAU, 6000U, 6000U, 0x0102U));

    network.clock(1000U);

    REQUIRE(callbackFired);
    REQUIRE(lastCommand == NET_ICC::REJECT_TRAFFIC);
    REQUIRE(lastDstId == 0x0A0B0CU);
    REQUIRE(lastSlot == 0x02U);
    REQUIRE(lastPeerId == 6000U);
    REQUIRE(lastSsrc == 6000U);
    REQUIRE(lastStreamId == 0x55AA55AAU);

    masterReceiver.close();
}

TEST_CASE("Network handles duplicate-connection NAKs by returning to waiting-connect", "[network][loopback]")
{
    const uint16_t masterPort = reserveLoopbackPort();
    REQUIRE(masterPort != 0U);

    const uint16_t localPort = reserveLoopbackPort();
    REQUIRE(localPort != 0U);

    Socket masterReceiver("127.0.0.1", masterPort);
    REQUIRE(masterReceiver.open(AF_INET));

    FrameQueue masterReceiverQueue(&masterReceiver, 0xB1B2U, false);
    FrameQueue masterSenderQueue(&masterReceiver, 0xD1D2U, false);

    sockaddr_storage networkDestination = {};
    uint32_t networkDestinationLen = 0U;
    REQUIRE(Socket::lookup("127.0.0.1", localPort, networkDestination, networkDestinationLen) == 0);

    TestableNetwork network("127.0.0.1", masterPort, localPort, 9001U, "loopback-password", true, false, true, false, false, false, true, true, true, true, false, false);
    network.enable(true);
    REQUIRE(network.open());

    completeHandshake(network, masterReceiverQueue, masterSenderQueue, networkDestination, networkDestinationLen, 9001U);

    std::vector<uint8_t> nakPayload(12U, 0x00U);
    nakPayload[10U] = static_cast<uint8_t>((NET_CONN_NAK_FNE_DUPLICATE_CONN >> 8U) & 0xFFU);
    nakPayload[11U] = static_cast<uint8_t>(NET_CONN_NAK_FNE_DUPLICATE_CONN & 0xFFU);
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, nakPayload,
        { NET_FUNC::NAK, NET_SUBFUNC::NOP }, 0x12345678U, 9001U, 9001U, 0x0102U));

    network.clock(1000U);

    REQUIRE(network.getStatusForTest() == NET_STAT_WAITING_CONNECT);
    REQUIRE(network.hasDuplicateConnFlagForTest());
    REQUIRE(network.getMaxRetryCountForTest() == 2U);
    REQUIRE(network.getRemotePeerIdForTest() == 0U);

    masterReceiver.close();
}

TEST_CASE("Network enables or disables metadata-transfer flags from the config ack", "[network][loopback]")
{
    const uint16_t masterPort = reserveLoopbackPort();
    REQUIRE(masterPort != 0U);

    const uint16_t localPort = reserveLoopbackPort();
    REQUIRE(localPort != 0U);

    Socket masterReceiver("127.0.0.1", masterPort);
    REQUIRE(masterReceiver.open(AF_INET));

    FrameQueue masterReceiverQueue(&masterReceiver, 0xE1E2U, false);
    FrameQueue masterSenderQueue(&masterReceiver, 0xF1F2U, false);

    sockaddr_storage networkDestination = {};
    uint32_t networkDestinationLen = 0U;
    REQUIRE(Socket::lookup("127.0.0.1", localPort, networkDestination, networkDestinationLen) == 0);

    TestableNetwork network("127.0.0.1", masterPort, localPort, 9002U, "loopback-password", true, false, true, false, false, false, true, true, true, true, false, false);
    network.enable(true);
    REQUIRE(network.open());

    network.setAllowActivityTransferForTest(false);
    network.setAllowDiagnosticTransferForTest(false);
    network.setStatusForTest(NET_STAT_WAITING_CONFIG);

    std::array<uint8_t, 8U> configAckPayload = { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, std::vector<uint8_t>(configAckPayload.begin(), configAckPayload.end()),
        { NET_FUNC::ACK, NET_SUBFUNC::NOP }, 0x12345678U, 9002U, 9002U, 0U));

    network.clock(1000U);

    REQUIRE(!network.getAllowActivityTransferForTest());
    REQUIRE(!network.getAllowDiagnosticTransferForTest());

    network.setAllowActivityTransferForTest(true);
    network.setAllowDiagnosticTransferForTest(true);

    network.setStatusForTest(NET_STAT_WAITING_CONFIG);
    configAckPayload[6U] = 0x80U;
    REQUIRE(sendLoopbackFrame(masterSenderQueue, networkDestination, networkDestinationLen, std::vector<uint8_t>(configAckPayload.begin(), configAckPayload.end()),
        { NET_FUNC::ACK, NET_SUBFUNC::NOP }, 0x12345678U, 9002U, 9002U, 0U));

    network.clock(1000U);

    REQUIRE(network.getAllowActivityTransferForTest());
    REQUIRE(network.getAllowDiagnosticTransferForTest());

    masterReceiver.close();
}

TEST_CASE("BaseNetwork emits announcement frames with the expected payloads while running", "[network][loopback]")
{
    const uint16_t masterPort = reserveLoopbackPort();
    REQUIRE(masterPort != 0U);

    const uint16_t localPort = reserveLoopbackPort();
    REQUIRE(localPort != 0U);

    Socket masterReceiver("127.0.0.1", masterPort);
    REQUIRE(masterReceiver.open(AF_INET));

    Socket metadataReceiver("127.0.0.1", masterPort + 1U);
    REQUIRE(metadataReceiver.open(AF_INET));

    FrameQueue masterReceiverQueue(&masterReceiver, 0x1111U, false);
    FrameQueue masterSenderQueue(&masterReceiver, 0x2222U, false);
    FrameQueue metadataReceiverQueue(&metadataReceiver, 0x3333U, false);

    sockaddr_storage networkDestination = {};
    uint32_t networkDestinationLen = 0U;
    REQUIRE(Socket::lookup("127.0.0.1", localPort, networkDestination, networkDestinationLen) == 0);

    TestableNetwork network("127.0.0.1", masterPort, localPort, 9003U, "loopback-password", true, false, true, false, false, false, true, true, true, true, false, false);
    network.enable(true);
    REQUIRE(network.open());

    completeHandshake(network, masterReceiverQueue, masterSenderQueue, networkDestination, networkDestinationLen, 9003U);

    REQUIRE(network.announceGroupAffiliation(0x123456U, 0x654321U));
    std::string payload;
    RTPHeader rtpHeader;
    RTPFNEHeader fneHeader;
    REQUIRE(waitForFrameMessage(metadataReceiverQueue, payload, rtpHeader, fneHeader));
    REQUIRE(fneHeader.getFunction() == NET_FUNC::ANNOUNCE);
    REQUIRE(fneHeader.getSubFunction() == NET_SUBFUNC::ANNC_SUBFUNC_GRP_AFFIL);
    REQUIRE(payload.size() == MSG_ANNC_GRP_AFFIL);
    const uint32_t grpSrc = GET_UINT24(reinterpret_cast<const uint8_t*>(payload.data()), 0U);
    const uint32_t grpDst = GET_UINT24(reinterpret_cast<const uint8_t*>(payload.data()), 3U);
    REQUIRE(grpSrc == 0x123456U);
    REQUIRE(grpDst == 0x654321U);

    REQUIRE(network.announceUnitRegistration(0x112233U));
    REQUIRE(waitForFrameMessage(metadataReceiverQueue, payload, rtpHeader, fneHeader));
    REQUIRE(fneHeader.getFunction() == NET_FUNC::ANNOUNCE);
    REQUIRE(fneHeader.getSubFunction() == NET_SUBFUNC::ANNC_SUBFUNC_UNIT_REG);
    REQUIRE(payload.size() == MSG_ANNC_UNIT_REG);
    const uint32_t unitRegId = GET_UINT24(reinterpret_cast<const uint8_t*>(payload.data()), 0U);
    REQUIRE(unitRegId == 0x112233U);

    std::unordered_map<uint32_t, uint32_t> affs = { {0x111111U, 0x222222U}, {0x333333U, 0x444444U} };
    REQUIRE(network.announceAffiliationUpdate(affs));
    REQUIRE(waitForFrameMessage(metadataReceiverQueue, payload, rtpHeader, fneHeader));
    REQUIRE(fneHeader.getFunction() == NET_FUNC::ANNOUNCE);
    REQUIRE(fneHeader.getSubFunction() == NET_SUBFUNC::ANNC_SUBFUNC_AFFILS);
    REQUIRE(payload.size() == 4U + (affs.size() * 8U));

    std::vector<uint32_t> regs = { 0xAAAAAAU, 0xBBBBBBU };
    REQUIRE(network.announceUnitRegUpdate(regs));
    REQUIRE(waitForFrameMessage(metadataReceiverQueue, payload, rtpHeader, fneHeader));
    REQUIRE(fneHeader.getFunction() == NET_FUNC::ANNOUNCE);
    REQUIRE(fneHeader.getSubFunction() == NET_SUBFUNC::ANNC_SUBFUNC_UNIT_REGS);
    REQUIRE(payload.size() == 4U + (regs.size() * 3U));

    std::vector<uint32_t> peers = { 0x010203U, 0x040506U };
    REQUIRE(network.announceSiteVCs(peers));
    REQUIRE(waitForFrameMessage(metadataReceiverQueue, payload, rtpHeader, fneHeader));
    REQUIRE(fneHeader.getFunction() == NET_FUNC::ANNOUNCE);
    REQUIRE(fneHeader.getSubFunction() == NET_SUBFUNC::ANNC_SUBFUNC_SITE_VC);
    REQUIRE(payload.size() == 4U + (peers.size() * 4U));

    masterReceiver.close();
}

TEST_CASE("BaseNetwork emits transfer and status frames over the metadata path when enabled", "[network][loopback]")
{
    const uint16_t masterPort = reserveLoopbackPort();
    REQUIRE(masterPort != 0U);

    const uint16_t localPort = reserveLoopbackPort();
    REQUIRE(localPort != 0U);

    Socket masterReceiver("127.0.0.1", masterPort);
    REQUIRE(masterReceiver.open(AF_INET));

    Socket metadataReceiver("127.0.0.1", masterPort + 1U);
    REQUIRE(metadataReceiver.open(AF_INET));

    FrameQueue masterReceiverQueue(&masterReceiver, 0x3333U, false);
    FrameQueue masterSenderQueue(&masterReceiver, 0x4444U, false);
    FrameQueue metadataReceiverQueue(&metadataReceiver, 0x5555U, false);

    sockaddr_storage networkDestination = {};
    uint32_t networkDestinationLen = 0U;
    REQUIRE(Socket::lookup("127.0.0.1", localPort, networkDestination, networkDestinationLen) == 0);

    TestableNetwork network("127.0.0.1", masterPort, localPort, 9004U, "loopback-password", true, false, true, false, false, false, true, true, true, true, false, false);
    network.enable(true);
    REQUIRE(network.open());

    completeHandshake(network, masterReceiverQueue, masterSenderQueue, networkDestination, networkDestinationLen, 9004U);

    REQUIRE(network.writeActLog("activity-test"));
    std::string payload;
    RTPHeader rtpHeader;
    RTPFNEHeader fneHeader;
    REQUIRE(waitForFrameMessage(metadataReceiverQueue, payload, rtpHeader, fneHeader));
    REQUIRE(fneHeader.getFunction() == NET_FUNC::TRANSFER);
    REQUIRE(fneHeader.getSubFunction() == NET_SUBFUNC::TRANSFER_SUBFUNC_ACTIVITY);
    REQUIRE(payload.find("activity-test") != std::string::npos);

    REQUIRE(network.writeDiagLog("diagnostic-test"));
    REQUIRE(waitForFrameMessage(metadataReceiverQueue, payload, rtpHeader, fneHeader));
    REQUIRE(fneHeader.getFunction() == NET_FUNC::TRANSFER);
    REQUIRE(fneHeader.getSubFunction() == NET_SUBFUNC::TRANSFER_SUBFUNC_DIAG);
    REQUIRE(payload.find("diagnostic-test") != std::string::npos);

    const auto uniqueLogId = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::string logRoot = "dvm-log-transfer-test-" + std::to_string(uniqueLogId);
    REQUIRE(LogInitialise(".", logRoot, 1U, 0U, false, false));
    LogSetNetwork(&network);

    ActivityLog("activity-wrapper-%u", 42U);
    REQUIRE(waitForFrameMessage(metadataReceiverQueue, payload, rtpHeader, fneHeader));
    REQUIRE(fneHeader.getFunction() == NET_FUNC::TRANSFER);
    REQUIRE(fneHeader.getSubFunction() == NET_SUBFUNC::TRANSFER_SUBFUNC_ACTIVITY);
    REQUIRE(payload.find("activity-wrapper-42") != std::string::npos);

    ActivityLogEx("P25", true, "activity-ex-wrapper-%u", 24U);
    REQUIRE(waitForFrameMessage(metadataReceiverQueue, payload, rtpHeader, fneHeader));
    REQUIRE(fneHeader.getFunction() == NET_FUNC::TRANSFER);
    REQUIRE(fneHeader.getSubFunction() == NET_SUBFUNC::TRANSFER_SUBFUNC_ACTIVITY);
    REQUIRE(payload.find("P25 RF activity-ex-wrapper-24") != std::string::npos);

    log_internal::LogInternal(2U, "diagnostic-wrapper-test");
    REQUIRE(waitForFrameMessage(metadataReceiverQueue, payload, rtpHeader, fneHeader));
    REQUIRE(fneHeader.getFunction() == NET_FUNC::TRANSFER);
    REQUIRE(fneHeader.getSubFunction() == NET_SUBFUNC::TRANSFER_SUBFUNC_DIAG);
    REQUIRE(payload.find("diagnostic-wrapper-test") != std::string::npos);

    LogSetNetwork(nullptr);
    LogFinalise();

    time_t now;
    ::time(&now);
    struct tm* tm = ::localtime(&now);
    char logFilename[256U];
    ::snprintf(logFilename, sizeof(logFilename), "./%s-%04d-%02d-%02d.log", logRoot.c_str(),
        tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday);
    REQUIRE(::remove(logFilename) == 0);

    json::object statusObj;
    REQUIRE(network.writePeerStatus(statusObj));
    REQUIRE(waitForFrameMessage(metadataReceiverQueue, payload, rtpHeader, fneHeader));
    REQUIRE(fneHeader.getFunction() == NET_FUNC::TRANSFER);
    REQUIRE(fneHeader.getSubFunction() == NET_SUBFUNC::TRANSFER_SUBFUNC_STATUS);
    REQUIRE(payload.size() > 0U);

    masterReceiver.close();
}

TEST_CASE("RTPStreamMultiplex detects lost and out-of-order sequences and resets on end-of-call", "[network][loopback]")
{
    RTPStreamMultiplex mux;

    mux.setPktSeq(0x1234U, 1U);

    uint16_t lastSeq = 0U;
    REQUIRE(mux.verifyStream(0x1234U, 1U, NET_FUNC::PROTOCOL, &lastSeq) == MUX_VALID_SUCCESS);
    REQUIRE(lastSeq == 1U);

    REQUIRE(mux.verifyStream(0x1234U, 3U, NET_FUNC::PROTOCOL, &lastSeq) == MUX_LOST_FRAMES);
    REQUIRE(lastSeq == 1U);

    REQUIRE(mux.verifyStream(0x1234U, 2U, NET_FUNC::PROTOCOL, &lastSeq) == MUX_OUT_OF_ORDER);
    REQUIRE(lastSeq == 3U);

    REQUIRE(mux.verifyStream(0x1234U, RTP_END_OF_CALL_SEQ, NET_FUNC::PROTOCOL, &lastSeq) == MUX_VALID_SUCCESS);
    REQUIRE_FALSE(mux.hasPktSeq(0x1234U));
}

TEST_CASE("First FNE connection is immediate and reconnect keeps its backoff", "[network][loopback]") 
{
    const uint16_t masterPort = reserveLoopbackPort();
    REQUIRE(masterPort != 0U);

    const uint16_t localPort = reserveLoopbackPort();
    REQUIRE(localPort != 0U);

    TestableNetwork network("127.0.0.1", masterPort, localPort, 9004U, "loopback-password", true, false, true, false, false, false, true, true, true, true, false, false);
    network.enable(true);
    REQUIRE(network.open());

    REQUIRE(network.readyToAttempt());
    REQUIRE(network.retrySeconds() == 10U);
    network.close();
    REQUIRE(network.open());
    REQUIRE_FALSE(network.readyToAttempt());
    REQUIRE(network.retrySeconds() == 10U);
    network.retryClock(9999U);
    REQUIRE_FALSE(network.readyToAttempt());
    network.retryClock(1U);
    REQUIRE(network.readyToAttempt());
    network.close();
}

TEST_CASE("Disabled open does not consume the initial connection", "[network][loopback]") 
{
    const uint16_t masterPort = reserveLoopbackPort();
    REQUIRE(masterPort != 0U);

    const uint16_t localPort = reserveLoopbackPort();
    REQUIRE(localPort != 0U);

    TestableNetwork network("127.0.0.1", masterPort, localPort, 9004U, "loopback-password", true, false, true, false, false, false, true, true, true, true, false, false);
    network.enable(true);
    REQUIRE(network.open());

    REQUIRE(network.readyToAttempt());
    network.close();
}

TEST_CASE("Network sends and receives explicit provisioning transactions", "[network][provisioning][socket]")
{
    const uint32_t peerId = 4242U;
    const uint16_t masterPort = reserveLoopbackPort();
    REQUIRE(masterPort > 0U);
    REQUIRE(masterPort < 65535U);
    const uint16_t localPort = reserveLoopbackPort();
    REQUIRE(localPort != 0U);
    Socket traffic("127.0.0.1", masterPort);
    Socket metadata("127.0.0.1", static_cast<uint16_t>(masterPort + 1U));
    REQUIRE(traffic.open(AF_INET));
    REQUIRE(metadata.open(AF_INET));
    FrameQueue trafficQueue(&traffic, 9999U, false);
    FrameQueue metadataQueue(&metadata, 9999U, false);
    sockaddr_storage destination {};
    uint32_t destinationLength = 0U;
    REQUIRE(Socket::lookup("127.0.0.1", localPort, destination, destinationLength) == 0);
    TestableNetwork network("127.0.0.1", masterPort, localPort, peerId, "provision-password",
        true, false, true, true, true, true, true, true, true, true, false, false);
    REQUIRE_FALSE(network.writeProvisioningRequest(provisioning::PeerType::HOST));
    network.enable(true);
    REQUIRE(network.open());

    uint32_t callbacks = 0U;
    provisioning::Bundle received;
    std::string failure;
    network.setProvisioningResponseCallback([&](const provisioning::Bundle& bundle, const std::string& error) {
        REQUIRE_FALSE(network.hasPendingProvisioning());
        ++callbacks;
        received = bundle;
        failure = error;
    });

    const auto begin = [&](uint32_t timeoutMs) {
        REQUIRE(network.writeProvisioningRequest(provisioning::PeerType::HOST, timeoutMs));
        REQUIRE(network.hasPendingProvisioning());
        std::string payload;
        RTPHeader rtp;
        RTPFNEHeader fne;
        REQUIRE(waitForFrameMessage(metadataQueue, payload, rtp, fne));
        REQUIRE(fne.getFunction() == NET_FUNC::PROVISION);
        REQUIRE(fne.getSubFunction() == NET_SUBFUNC::NOP);
        REQUIRE(fne.getPeerId() == peerId);
        REQUIRE(fne.getStreamId() != 0U);
        provisioning::Request request;
        REQUIRE(provisioning::Provisioning::decodeRequest(reinterpret_cast<const uint8_t*>(payload.data()), payload.size(),
            "provision-password", static_cast<uint32_t>(std::time(nullptr)), request));
        REQUIRE(request.peerId == peerId);
        return std::make_pair(request, fne.getStreamId());
    };
    const auto responseFragments = [&](const provisioning::Bundle& bundle, const provisioning::Request& request, bool tamper) {
        std::vector<uint8_t> wire;
        REQUIRE(provisioning::Provisioning::encodeBundle(bundle, request.nonce, "provision-password", wire));
        if (tamper)
            wire.back() ^= 1U;
        PacketBuffer packets(true, "Network provisioning test");
        REQUIRE(packets.encode(wire.data(), wire.size()));
        std::vector<std::vector<uint8_t>> fragments;
        // Deliberately deliver legacy block zero last to exercise real reassembly.
        for (size_t i = packets.fragments.size(); i > 0U; --i) {
            auto fragment = packets.fragments.find(static_cast<uint16_t>(i - 1U));
            REQUIRE(fragment != packets.fragments.end());
            fragments.emplace_back(fragment->second->data, fragment->second->data + FRAG_SIZE);
        }
        return fragments;
    };
    const auto send = [&](const std::vector<std::vector<uint8_t>>& fragments, uint32_t streamId, FrameQueue& sender) {
        for (const auto& fragment : fragments) {
            REQUIRE(sendLoopbackFrame(sender, destination, destinationLength, fragment,
                { NET_FUNC::PROVISION, NET_SUBFUNC::NOP }, streamId, peerId, 9999U, RTP_END_OF_CALL_SEQ));
            network.clock(1U);
        }
    };
    const auto pump = [&]() {
        for (uint32_t i = 0U; i < 50U && callbacks == 0U; ++i) {
            network.clock(1U);
            std::this_thread::sleep_for(std::chrono::milliseconds(1U));
        }
    };

    provisioning::Bundle bundle;
    bundle.peerId = peerId;
    bundle.configuration = "system:\n    identity: managed\nnetwork:\n    remoteProvision: true\n    updateLookups: true\n";
    bundle.identifierTable = "0,851000000,6.25,-45,12.5\n";
    for (uint32_t i = 0U; i < 200U; ++i)
        bundle.configuration += "# unique comment " + std::to_string(i * 7919U) + "\n";

    SECTION("full response before registration and duplicate completion")
    {
        const auto transaction = begin(1000U);
        REQUIRE_FALSE(network.writeProvisioningRequest(provisioning::PeerType::PATCH));
        const auto fragments = responseFragments(bundle, transaction.first, false);
        REQUIRE(fragments.size() > 1U);
        send({ fragments.front() }, transaction.second, metadataQueue);
        REQUIRE(callbacks == 0U);
        send(fragments, transaction.second, metadataQueue);
        pump();
        REQUIRE(callbacks == 1U);
        REQUIRE(failure.empty());
        REQUIRE(received.configuration == bundle.configuration);
        REQUIRE(received.identifierTable == bundle.identifierTable);
        REQUIRE(network.getStatusForTest() == NET_STAT_WAITING_CONNECT);
        send(fragments, transaction.second, metadataQueue);
        REQUIRE(callbacks == 1U);
    }
    SECTION("pre-login provisioning suppresses the normal handshake")
    {
        begin(30000U);
        network.clock(11000U);
        REQUIRE(network.hasPendingProvisioning());
        REQUIRE(network.getStatusForTest() == NET_STAT_WAITING_CONNECT);
        int length = 0;
        sockaddr_storage source {};
        uint32_t sourceLength = 0U;
        REQUIRE(trafficQueue.read(length, source, sourceLength) == nullptr);
        REQUIRE(sendLoopbackFrame(trafficQueue, destination, destinationLength, std::vector<uint8_t>(10U, 0U),
            { NET_FUNC::ACK, NET_SUBFUNC::NOP }, 1U, peerId, 9999U, RTP_END_OF_CALL_SEQ));
        network.clock(1U);
        REQUIRE(network.getStatusForTest() == NET_STAT_WAITING_CONNECT);
        REQUIRE(callbacks == 0U);
    }
    SECTION("invalid options never start a transaction")
    {
        REQUIRE_FALSE(network.writeProvisioningRequest(provisioning::PeerType::HOST, 0U));
        REQUIRE_FALSE(network.writeProvisioningRequest(provisioning::PeerType::HOST, 120001U));
        REQUIRE_FALSE(network.writeProvisioningRequest(static_cast<provisioning::PeerType>(0U)));
        network.setStatusForTest(NET_STAT_WAITING_LOGIN);
        REQUIRE_FALSE(network.writeProvisioningRequest(provisioning::PeerType::HOST));
        REQUIRE_FALSE(network.hasPendingProvisioning());
        REQUIRE(callbacks == 0U);
    }
    SECTION("existing transport encryption also protects provisioning")
    {
        std::array<uint8_t, 32U> key {};
        key.fill(0x37U);
        network.setPresharedKey(key.data());
        metadata.setPresharedKey(key.data());
        const auto transaction = begin(1000U);
        send(responseFragments(bundle, transaction.first, false), transaction.second, metadataQueue);
        pump();
        REQUIRE(callbacks == 1U);
        REQUIRE(failure.empty());
        REQUIRE(received.identifierTable == bundle.identifierTable);
    }
    SECTION("authenticated status responses")
    {
        for (auto status : { provisioning::Status::UNASSIGNED,
                 provisioning::Status::INCOMPATIBLE, provisioning::Status::UNAVAILABLE }) {
            const auto transaction = begin(1000U);
            bundle.status = status;
            bundle.configuration.clear();
            bundle.identifierTable.clear();
            callbacks = 0U;
            send(responseFragments(bundle, transaction.first, false), transaction.second, metadataQueue);
            pump();
            REQUIRE(callbacks == 1U);
            REQUIRE(failure.empty());
            REQUIRE(received.status == status);
        }
    }
    SECTION("metadata source and transaction stream are enforced")
    {
        const auto transaction = begin(1000U);
        const auto fragments = responseFragments(bundle, transaction.first, false);
        send(fragments, transaction.second, trafficQueue);
        REQUIRE(callbacks == 0U);
        send(fragments, transaction.second ^ 0x80000000U, metadataQueue);
        REQUIRE(callbacks == 0U);
        REQUIRE(network.hasPendingProvisioning());
        send(fragments, transaction.second, metadataQueue);
        pump();
        REQUIRE(callbacks == 1U);
        REQUIRE(failure.empty());
    }
    SECTION("invalid authentication is rejected")
    {
        const auto transaction = begin(1000U);
        send(responseFragments(bundle, transaction.first, true), transaction.second, metadataQueue);
        pump();
        REQUIRE(callbacks == 1U);
        REQUIRE_FALSE(failure.empty());
        REQUIRE_FALSE(network.hasPendingProvisioning());
    }
    SECTION("nonce identity and type are checked")
    {
        const auto transaction = begin(1000U);
        auto request = transaction.first;
        SECTION("wrong nonce")
        {
            request.nonce[0U] ^= 1U;
        }
        SECTION("wrong payload peer")
        {
            bundle.peerId += 1U;
        }
        SECTION("wrong executable")
        {
            bundle.type = provisioning::PeerType::PATCH;
        }
        send(responseFragments(bundle, request, false), transaction.second, metadataQueue);
        pump();
        REQUIRE(callbacks == 1U);
        REQUIRE_FALSE(failure.empty());
    }
    SECTION("managed asset validation precedes callback success")
    {
        const auto transaction = begin(1000U);
        bundle.configuration = "system:\n    identity: managed\nnetwork:\n    remoteProvision: true\n    updateLookups: false\n";
        send(responseFragments(bundle, transaction.first, false), transaction.second, metadataQueue);
        pump();
        REQUIRE(callbacks == 1U);
        REQUIRE_FALSE(failure.empty());
    }
    SECTION("managed connection settings are accepted before composition")
    {
        const auto transaction = begin(1000U);
        bundle.configuration += "    password: remote-password\n";
        send(responseFragments(bundle, transaction.first, false), transaction.second, metadataQueue);
        pump();
        REQUIRE(callbacks == 1U);
        REQUIRE(failure.empty());
        REQUIRE(received.configuration == bundle.configuration);
    }
    SECTION("short fragments fail without indexing")
    {
        const auto transaction = begin(1000U);
        send({ std::vector<uint8_t>(1U, 0U) }, transaction.second, metadataQueue);
        pump();
        REQUIRE(callbacks == 1U);
        REQUIRE_FALSE(failure.empty());
    }
    SECTION("timeout releases partial state and allows a fresh request")
    {
        const auto transaction = begin(10U);
        auto fragments = responseFragments(bundle, transaction.first, false);
        send({ fragments.front() }, transaction.second, metadataQueue);
        REQUIRE(callbacks == 0U);
        network.clock(10U);
        REQUIRE(callbacks == 1U);
        REQUIRE_FALSE(failure.empty());
        REQUIRE_FALSE(network.hasPendingProvisioning());
        const auto next = begin(1000U);
        REQUIRE(next.first.nonce != transaction.first.nonce);
        REQUIRE(next.second != transaction.second);
        callbacks = 0U;
        send(fragments, transaction.second, metadataQueue);
        REQUIRE(callbacks == 0U);
        send(responseFragments(bundle, next.first, false), next.second, metadataQueue);
        pump();
        REQUIRE(callbacks == 1U);
        REQUIRE(failure.empty());
    }
    SECTION("close reopen and disable cancel without callbacks")
    {
        begin(1000U);
        SECTION("close")
        {
            network.close();
        }
        SECTION("reopen")
        {
            REQUIRE(network.open());
        }
        SECTION("disable")
        {
            network.enable(false);
        }
        REQUIRE_FALSE(network.hasPendingProvisioning());
        REQUIRE(callbacks == 0U);
    }
    SECTION("callback may start the next request")
    {
        const auto transaction = begin(1000U);
        bool nextSent = false;
        network.setProvisioningResponseCallback([&](const provisioning::Bundle&, const std::string& error) {
            ++callbacks;
            REQUIRE(error.empty());
            nextSent = network.writeProvisioningRequest(provisioning::PeerType::HOST);
        });
        send(responseFragments(bundle, transaction.first, false), transaction.second, metadataQueue);
        pump();
        REQUIRE(callbacks == 1U);
        REQUIRE(nextSent);
        REQUIRE(network.hasPendingProvisioning());
    }
    SECTION("running connection keeps its socket and clocks heartbeat timers")
    {
        completeHandshake(network, trafficQueue, trafficQueue, destination, destinationLength, peerId);
        REQUIRE(network.getStatusForTest() == NET_STAT_RUNNING);
        const auto transaction = begin(1000U);
        network.retryClock(network.retrySeconds() * 1000U);
        bool expectFailure = false;
        SECTION("fragment receipt")
        {
            send(responseFragments(bundle, transaction.first, false), transaction.second, metadataQueue);
            pump();
        }
        SECTION("provisioning timeout")
        {
            expectFailure = true;
            network.clock(1000U);
        }
        REQUIRE(callbacks == 1U);
        REQUIRE(failure.empty() == !expectFailure);
        REQUIRE(network.getStatusForTest() == NET_STAT_RUNNING);
        std::string ping;
        RTPHeader rtp;
        RTPFNEHeader fne;
        REQUIRE(waitForFrameMessage(trafficQueue, ping, rtp, fne));
        REQUIRE(fne.getFunction() == NET_FUNC::PING);
    }
    network.close();
}

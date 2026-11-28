// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Test Suite
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Bryan Biedenkapp, N2PLL
 *
 */
#include "host/Defines.h"
#include "common/lookups/ChannelLookup.h"
#include "common/lookups/IdenTableLookup.h"
#include "common/lookups/RSSIInterpolator.h"
#include "common/lookups/RadioIdLookup.h"
#include "common/lookups/TalkgroupRulesLookup.h"
#include "common/network/Network.h"
#include "common/network/NetRPC.h"
#include "common/dmr/DMRDefines.h"
#include "common/dmr/Sync.h"
#include "common/dmr/SlotType.h"
#include "common/dmr/data/DataHeader.h"
#include "common/dmr/lc/LC.h"
#include "common/dmr/lc/FullLC.h"
#include "common/dmr/data/NetData.h"
#include "host/modem/Modem.h"
#include "modem/port/IModemPort.h"
#include "host/HostTestHooks.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

extern network::NetRPC* g_RPC;
#include "host/dmr/Control.h"

// ---------------------------------------------------------------------------
//  Global Functions
// ---------------------------------------------------------------------------
namespace {

/**
 * @brief Builds one DMR talkgroup rule for controller admission tests.
 * @param tgId Talkgroup ID.
 * @param slot DMR slot.
 * @param permittedRIDs RIDs admitted to the talkgroup.
 * @returns TalkgroupRuleGroupVoice Test rule.
 */
lookups::TalkgroupRuleGroupVoice admissionRule(uint32_t tgId, uint8_t slot, const std::vector<uint32_t>& permittedRIDs)
{
    lookups::TalkgroupRuleGroupVoiceSource source;
    source.tgId(tgId);
    source.tgSlot(slot);

    lookups::TalkgroupRuleConfig config;
    config.active(true);
    config.permittedRIDs(permittedRIDs);

    lookups::TalkgroupRuleGroupVoice rule;
    rule.source(source);
    rule.config(config);
    return rule;
}

/**
 * @brief Helper function to calculate the number of timer ticks needed to expire a given timer.
 * @param timer The timer for which to calculate the expiration ticks.
 * @returns uint32_t The number of timer ticks needed to expire the timer.
 */
uint32_t expireTimerTicks(const Timer& timer)
{
    return (timer.getTimeout() + 1U) * 1000U;
}

/**
 * @brief Finds an available loopback UDP port.
 * @returns uint16_t A free UDP port, or 0 on failure.
 */
uint16_t reserveLoopbackPort()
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
 * @brief Builds a DMR voice header payload.
 * @param payload The buffer to store the DMR voice header payload.
 * @param srcId The source ID for the DMR header.
 * @param dstId The destination ID for the DMR header.
 * @param group True if the header is for a group call, false for a private call.
 */
void buildDMRVoiceHeaderPayload(uint8_t* payload, uint32_t srcId, uint32_t dstId, bool group)
{
    using namespace dmr;
    using namespace dmr::defines;

    ::memset(payload, 0x00U, DMR_FRAME_LENGTH_BYTES);
    Sync::addDMRDataSync(payload, false);

    lc::LC lc(group ? FLCO::GROUP : FLCO::PRIVATE, srcId, dstId);
    lc::FullLC fullLC;
    fullLC.encode(lc, payload, DataType::VOICE_LC_HEADER);

    SlotType slotType;
    slotType.setColorCode(1U);
    slotType.setDataType(DataType::VOICE_LC_HEADER);
    slotType.encode(payload);
}

/**
 * @brief Builds a DMR terminator payload.
 * @param payload The buffer to store the DMR terminator payload.
 * @param srcId The source ID for the DMR header.
 * @param dstId The destination ID for the DMR header.
 * @param group True if the header is for a group call, false for a private call.
 */
void buildDMRTerminatorPayload(uint8_t* payload, uint32_t srcId, uint32_t dstId, bool group)
{
    using namespace dmr;
    using namespace dmr::defines;

    ::memset(payload, 0x00U, DMR_FRAME_LENGTH_BYTES);
    Sync::addDMRDataSync(payload, false);

    lc::LC lc(group ? FLCO::GROUP : FLCO::PRIVATE, srcId, dstId);
    lc::FullLC fullLC;
    fullLC.encode(lc, payload, DataType::TERMINATOR_WITH_LC);

    SlotType slotType;
    slotType.setColorCode(1U);
    slotType.setDataType(DataType::TERMINATOR_WITH_LC);
    slotType.encode(payload);
}

/**
 * @brief Builds a DMR voice sync payload.
 * @param payload The buffer to store the DMR voice sync payload.
 */
void buildDMRVoiceSyncPayload(uint8_t* payload)
{
    ::memset(payload, 0x00U, dmr::defines::DMR_FRAME_LENGTH_BYTES);
    dmr::Sync::addDMRAudioSync(payload, false);
}

/**
 * @brief Builds a DMR unconfirmed packet-data header payload.
 * @param[out] payload The buffer to store the DMR data header payload.
 * @param[in] srcId The source ID for the DMR header.
 * @param[in] dstId The destination ID for the DMR header.
 * @param[in] blocksToFollow Number of packet-data blocks expected after the header.
 */
void buildDMRDataHeaderPayload(uint8_t* payload, uint32_t srcId, uint32_t dstId, uint32_t blocksToFollow)
{
    using namespace dmr;
    using namespace dmr::defines;

    ::memset(payload, 0x00U, DMR_FRAME_LENGTH_BYTES);

    data::DataHeader header;
    header.setGI(true);
    header.setDPF(DPF::UNCONFIRMED_DATA);
    header.setSAP(0x00U);
    header.setSrcId(srcId);
    header.setDstId(dstId);
    header.setBlocksToFollow(blocksToFollow);
    header.encode(payload);

    SlotType slotType;
    slotType.setColorCode(1U);
    slotType.setDataType(DataType::DATA_HEADER);
    slotType.encode(payload);
    Sync::addDMRDataSync(payload, false);
}

} // namespace

// ---------------------------------------------------------------------------
//  Class Declaration
// ---------------------------------------------------------------------------

/**
 * @brief Dummy implementation of a modem port for testing purposes.
 */
class DMRTestModemPort final : public modem::port::IModemPort {
public:
    /**
     * @brief Finalizes the instance of the DMRTestModemPort class.
     */
    ~DMRTestModemPort() override = default;

    /**
     * @brief Opens the modem port.
     * @returns bool True if the modem port was successfully opened, false otherwise.
     */
    bool open() override { return true; }

    /**
     * @brief Reads data from the modem port.
     * @param buffer The buffer to store the read data.
     * @param length The number of bytes to read.
     * @returns int The number of bytes actually read.
     */
    int read(uint8_t* buffer, uint32_t length) override 
    { 
        (void)buffer; 
        (void)length; 
        return 0; 
    }

    /**
     * @brief Writes data to the modem port.
     * @param buffer The buffer containing the data to write.
     * @param length The number of bytes to write.
     * @returns int The number of bytes actually written.
     */
    int write(const uint8_t* buffer, uint32_t length) override 
    { 
        (void)buffer; 
        return static_cast<int>(length); 
    }
    
    /**
     * @brief Closes the modem port.
     */
    void close() override {}
};

/**
 * @brief Lightweight network test double that records DMR reset calls.
 */
class DMRTestNetwork final : public network::Network {
public:
    /**
     * @brief Initializes a new instance of the DMRTestNetwork class.
     * @param localPort The local port number.
     * @param peerId The peer ID.
     */
    DMRTestNetwork(uint16_t localPort = 0U, uint32_t peerId = 1U, bool disallowUnitToUnit = false) :
        network::Network("127.0.0.1", 1U, localPort, peerId, "test", true, true, true, false, false, false, true, true, false, false, false, false, disallowUnitToUnit),
        m_resetDMRCount(0U)
    {
        // keep protocol gates deterministic for this P25-focused harness
        m_dmrEnabled = true;
        m_p25Enabled = false;
        m_nxdnEnabled = false;
        m_analogEnabled = false;
    }

    /** @brief Marks the test network as ready to accept outbound frames. */
    void activateForTest() { m_status = network::NET_STAT_RUNNING; }

    /** @brief Gets the next outbound packet sequence value. */
    uint16_t outboundSequence() const { return m_pktSeq; }

    /**
     * @brief Activates the loopback network connection.
     * @param remoteAddress The remote address to connect to.
     * @param remotePort The remote port to connect to.
     * @returns bool True if the loopback network connection was successfully activated, false otherwise.
     */
    bool activateLoopback(const std::string& remoteAddress, uint16_t remotePort)
    {
        if (network::udp::Socket::lookup(remoteAddress, remotePort, m_addr, m_addrLen) != 0) {
            return false;
        }

        if (!m_socket->open(m_addr.ss_family)) {
            return false;
        }

        m_enabled = true;
        m_status = network::NET_STAT_RUNNING;
        return true;
    }

    /**
     * @brief Sends a DMR network voice LC header frame.
     */
    bool sendDMRVoiceHeader(uint32_t targetPeerId, uint32_t streamId, uint16_t seq, uint32_t slotNo, uint32_t srcId, uint32_t dstId, bool group = true)
    {
        using namespace dmr::defines;

        dmr::data::NetData data;
        data.setSlotNo(slotNo);
        data.setSrcId(srcId);
        data.setDstId(dstId);
        data.setFLCO(group ? FLCO::GROUP : FLCO::PRIVATE);
        data.setControl(0x00U);
        data.setN(0U);
        data.setSeqNo((uint8_t)(seq & 0xFFU));
        data.setDataType(DataType::VOICE_LC_HEADER);

        uint8_t payload[DMR_FRAME_LENGTH_BYTES];
        buildDMRVoiceHeaderPayload(payload, srcId, dstId, group);
        data.setData(payload);

        uint32_t messageLength = 0U;
        UInt8Array message = createDMR_Message(messageLength, streamId, data);
        if (message == nullptr || messageLength == 0U) {
            return false;
        }

        return m_frameQueue->write(message.get(), messageLength, streamId, targetPeerId, m_peerId,
            { network::NET_FUNC::PROTOCOL, network::NET_SUBFUNC::PROTOCOL_SUBFUNC_DMR }, seq, m_addr, m_addrLen);
    }

    /**
     * @brief Sends a DMR network voice sync frame.
     */
    bool sendDMRVoiceSync(uint32_t targetPeerId, uint32_t streamId, uint16_t seq, uint32_t slotNo, uint32_t srcId, uint32_t dstId, bool group = true)
    {
        using namespace dmr::defines;

        dmr::data::NetData data;
        data.setSlotNo(slotNo);
        data.setSrcId(srcId);
        data.setDstId(dstId);
        data.setFLCO(group ? FLCO::GROUP : FLCO::PRIVATE);
        data.setControl(0x00U);
        data.setN(0U);
        data.setSeqNo((uint8_t)(seq & 0xFFU));
        data.setDataType(DataType::VOICE_SYNC);

        uint8_t payload[DMR_FRAME_LENGTH_BYTES];
        buildDMRVoiceSyncPayload(payload);
        data.setData(payload);

        uint32_t messageLength = 0U;
        UInt8Array message = createDMR_Message(messageLength, streamId, data);
        if (message == nullptr || messageLength == 0U) {
            return false;
        }

        return m_frameQueue->write(message.get(), messageLength, streamId, targetPeerId, m_peerId,
            { network::NET_FUNC::PROTOCOL, network::NET_SUBFUNC::PROTOCOL_SUBFUNC_DMR }, seq, m_addr, m_addrLen);
    }

    /**
     * @brief Sends a DMR network terminator frame.
     */
    bool sendDMRTerminator(uint32_t targetPeerId, uint32_t streamId, uint16_t seq, uint32_t slotNo, uint32_t srcId, uint32_t dstId, bool group = true)
    {
        using namespace dmr::defines;

        dmr::data::NetData data;
        data.setSlotNo(slotNo);
        data.setSrcId(srcId);
        data.setDstId(dstId);
        data.setFLCO(group ? FLCO::GROUP : FLCO::PRIVATE);
        data.setControl(0x00U);
        data.setN(0U);
        data.setSeqNo((uint8_t)(seq & 0xFFU));
        data.setDataType(DataType::TERMINATOR_WITH_LC);

        uint8_t payload[DMR_FRAME_LENGTH_BYTES];
        buildDMRTerminatorPayload(payload, srcId, dstId, group);
        data.setData(payload);

        uint32_t messageLength = 0U;
        UInt8Array message = createDMR_Message(messageLength, streamId, data);
        if (message == nullptr || messageLength == 0U) {
            return false;
        }

        return m_frameQueue->write(message.get(), messageLength, streamId, targetPeerId, m_peerId,
            { network::NET_FUNC::PROTOCOL, network::NET_SUBFUNC::PROTOCOL_SUBFUNC_DMR }, seq, m_addr, m_addrLen);
    }

    /**
     * @brief
     */
    void resetDMR(uint32_t slotNo) override
    {
        ++m_resetDMRCount;
        network::Network::resetDMR(slotNo);
    }

    /**
     * @brief Returns the number of times the DMR subsystem has been reset.
     * @returns uint32_t The number of times the DMR subsystem has been reset.
     */
    uint32_t resetDMRCount() const
    {
        return m_resetDMRCount;
    }

    /**
     * @brief Returns the currently locked incoming DMR stream ID for a slot.
     * @param slotNo Logical DMR slot number (1 or 2).
     * @returns uint32_t Active incoming stream lock ID, or 0 when unlocked.
     */
    uint32_t rxDMRStreamId(uint32_t slotNo) const
    {
        return m_rxDMRStreamId[slotNo - 1U];
    }

private:
    uint32_t m_resetDMRCount;
};

// ---------------------------------------------------------------------------
//  Class Declaration
// ---------------------------------------------------------------------------

/**
 * @brief Harness class for testing DMR host control functionality.
 */
class DMRHostHarness {
public:
    /**
     * @brief Initializes a new instance of the DMRHostHarness class.
     * @param authoritative Indicates whether the host is authoritative.
     */
    explicit DMRHostHarness(bool authoritative = true, bool withNetwork = false, uint16_t networkLocalPort = 0U, uint32_t networkPeerId = 1U,
        bool disallowUnitToUnit = false, bool tgAcl = false) :
        m_rpc("127.0.0.1", 1U, 0U, "test", false),
        m_modem(new DMRTestModemPort(), false, false, false, false, false, false,
            0U, 0U, 0U, 4096U, 4096U, 1024U, true, true, false, false, false, false),
        m_chLookup(),
        m_ridLookup("", 0U, false, false),
        m_tidLookup("", 0U, tgAcl, false),
        m_idenLookup("", 0U),
        m_rssiMapper(),
        m_network(withNetwork ? new DMRTestNetwork(networkLocalPort, networkPeerId, disallowUnitToUnit) : nullptr),
        m_control(nullptr)
    {
        g_RPC = &m_rpc;
        m_modem.setModeParams(true, false, false);

        m_control = new dmr::Control(authoritative, 1U, 1U, 4096U, false, false, 5U, 2U,
            &m_modem, m_network, false, &m_chLookup, &m_ridLookup, &m_tidLookup, &m_idenLookup,
            &m_rssiMapper, 60U, false, false, false, true, true);
    }
    /**
     * @brief Finalizes an instance of the DMRHostHarness class.
     */
    ~DMRHostHarness()
    {
        delete m_control;
        HostTestHooks::dmrDetachNetwork();
        delete m_network;
        g_RPC = nullptr;
    }

    DMRTestNetwork* network() const
    {
        return m_network;
    }

public:
    network::NetRPC m_rpc;
    modem::Modem m_modem;
    lookups::ChannelLookup m_chLookup;
    lookups::RadioIdLookup m_ridLookup;
    lookups::TalkgroupRulesLookup m_tidLookup;
    lookups::IdenTableLookup m_idenLookup;
    lookups::RSSIInterpolator m_rssiMapper;
    DMRTestNetwork* m_network;
    dmr::Control* m_control;
};

TEST_CASE("DMR blocks inbound and outbound unit-to-unit network traffic", "[dmr][host][network][u2u][u2u-block]")
{
    DMRHostHarness harness(true, true, 0U, 1U, true);
    dmr::Slot* slot = HostTestHooks::dmrSlot1(*harness.m_control);

    harness.network()->activateForTest();
    REQUIRE(HostTestHooks::dmrStartRFVoiceCall(*slot, 1001U, 2001U, false));
    REQUIRE(harness.network()->outboundSequence() == 0U);
    HostTestHooks::dmrClearRFCall(*slot);

    HostTestHooks::dmrStartNetVoiceCall(*slot, 1001U, 2001U, false);
    REQUIRE(HostTestHooks::dmrNetState(*slot) == RS_NET_IDLE);

    HostTestHooks::dmrStartNetVoiceCall(*slot, 1001U, 3001U, true);
    REQUIRE(HostTestHooks::dmrNetState(*slot) == RS_NET_AUDIO);
}

TEST_CASE("DMR host e2e loopback handles missed frames without dropping active call", "[dmr][host][control][net][e2e]")
{
    const uint16_t hostPort = reserveLoopbackPort();
    const uint16_t senderPort = reserveLoopbackPort();
    REQUIRE(hostPort != 0U);
    REQUIRE(senderPort != 0U);
    REQUIRE(hostPort != senderPort);

    const uint32_t hostPeerId = 7001U;
    const uint32_t streamId = 0x610001U;

    DMRHostHarness harness(true, true, hostPort, hostPeerId);
    DMRTestNetwork sender(senderPort, 7002U);

    REQUIRE(harness.network() != nullptr);
    REQUIRE(harness.network()->activateLoopback("127.0.0.1", senderPort));
    REQUIRE(sender.activateLoopback("127.0.0.1", hostPort));

    REQUIRE(sender.sendDMRVoiceHeader(hostPeerId, streamId, 100U, 1U, 1001U, 2001U));

    for (uint32_t i = 0U; i < 40U; i++) {
        harness.network()->clock(1U);
        harness.m_control->clock();
        if (HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO) {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO);
    REQUIRE(harness.m_control->getLastSrcId(1U) == 1001U);
    REQUIRE(harness.m_control->getLastDstId(1U) == 2001U);

    // Skip one RTP sequence (101) to emulate a missing network frame.
    REQUIRE(sender.sendDMRVoiceSync(hostPeerId, streamId, 102U, 1U, 1001U, 2001U));

    for (uint32_t i = 0U; i < 20U; i++) {
        harness.network()->clock(1U);
        harness.m_control->clock();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO);
    REQUIRE(HostTestHooks::dmrNetworkWatchdog(*HostTestHooks::dmrSlot1(*harness.m_control)).isRunning());
    REQUIRE(harness.m_control->getLastSrcId(1U) == 1001U);
    REQUIRE(harness.m_control->getLastDstId(1U) == 2001U);
}

TEST_CASE("DMR host e2e loopback handles dropped call terminator and returns idle", "[dmr][host][control][net][e2e]")
{
    const uint16_t hostPort = reserveLoopbackPort();
    const uint16_t senderPort = reserveLoopbackPort();
    REQUIRE(hostPort != 0U);
    REQUIRE(senderPort != 0U);
    REQUIRE(hostPort != senderPort);

    const uint32_t hostPeerId = 7003U;
    const uint32_t streamId = 0x610002U;

    DMRHostHarness harness(true, true, hostPort, hostPeerId);
    DMRTestNetwork sender(senderPort, 7004U);

    REQUIRE(harness.network() != nullptr);
    REQUIRE(harness.network()->activateLoopback("127.0.0.1", senderPort));
    REQUIRE(sender.activateLoopback("127.0.0.1", hostPort));

    REQUIRE(sender.sendDMRVoiceHeader(hostPeerId, streamId, 200U, 1U, 1101U, 2101U));

    for (uint32_t i = 0U; i < 40U; i++) {
        harness.network()->clock(1U);
        harness.m_control->clock();
        if (HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO) {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO);
    REQUIRE(sender.sendDMRTerminator(hostPeerId, streamId, RTP_END_OF_CALL_SEQ, 1U, 1101U, 2101U));

    for (uint32_t i = 0U; i < 50U; i++) {
        harness.network()->clock(1U);
        harness.m_control->clock();
        if (HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_IDLE) {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_IDLE);
    REQUIRE_FALSE(HostTestHooks::dmrNetworkWatchdog(*HostTestHooks::dmrSlot1(*harness.m_control)).isRunning());
}

TEST_CASE("DMR host e2e loopback times out stale call and resets stream state", "[dmr][host][control][net][e2e]")
{
    const uint16_t hostPort = reserveLoopbackPort();
    const uint16_t senderPort = reserveLoopbackPort();
    REQUIRE(hostPort != 0U);
    REQUIRE(senderPort != 0U);
    REQUIRE(hostPort != senderPort);

    const uint32_t hostPeerId = 7005U;
    const uint32_t streamId = 0x610003U;

    DMRHostHarness harness(true, true, hostPort, hostPeerId);
    DMRTestNetwork sender(senderPort, 7006U);

    REQUIRE(harness.network() != nullptr);
    REQUIRE(harness.network()->activateLoopback("127.0.0.1", senderPort));
    REQUIRE(sender.activateLoopback("127.0.0.1", hostPort));

    REQUIRE(sender.sendDMRVoiceHeader(hostPeerId, streamId, 300U, 1U, 1201U, 2201U));

    for (uint32_t i = 0U; i < 40U; i++) {
        harness.network()->clock(1U);
        harness.m_control->clock();
        if (HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO) {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO);
    REQUIRE(harness.network()->resetDMRCount() == 0U);

    HostTestHooks::dmrNetworkWatchdog(*HostTestHooks::dmrSlot1(*harness.m_control)).clock(
        expireTimerTicks(HostTestHooks::dmrNetworkWatchdog(*HostTestHooks::dmrSlot1(*harness.m_control))));
    HostTestHooks::dmrSlot1(*harness.m_control)->clock();

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_IDLE);
    REQUIRE(harness.network()->resetDMRCount() == 1U);
}

TEST_CASE("DMR host e2e loopback preserves a continuing network stream across an RF collision", "[dmr][host][control][net][e2e]")
{
    const uint16_t hostPort = reserveLoopbackPort();
    const uint16_t senderPort = reserveLoopbackPort();
    REQUIRE(hostPort != 0U);
    REQUIRE(senderPort != 0U);
    REQUIRE(hostPort != senderPort);

    const uint32_t hostPeerId = 7011U;
    const uint32_t streamId = 0x610201U;

    DMRHostHarness harness(true, true, hostPort, hostPeerId);
    DMRTestNetwork sender(senderPort, 7012U);

    REQUIRE(harness.network() != nullptr);
    REQUIRE(harness.network()->activateLoopback("127.0.0.1", senderPort));
    REQUIRE(sender.activateLoopback("127.0.0.1", hostPort));

    HostTestHooks::dmrSetRFCall(*HostTestHooks::dmrSlot1(*harness.m_control), 1401U, 2401U);
    REQUIRE(sender.sendDMRVoiceHeader(hostPeerId, streamId, 600U, 1U, 1501U, 2501U));

    for (uint32_t i = 0U; i < 40U; i++) {
        sender.clock(1U);
        harness.network()->clock(1U);
        harness.m_control->clock();
        if (harness.network()->rxDMRStreamId(1U) == streamId) {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_IDLE);
    REQUIRE(harness.network()->rxDMRStreamId(1U) == streamId);
    REQUIRE(harness.network()->resetDMRCount() == 0U);

    HostTestHooks::dmrClearRFCall(*HostTestHooks::dmrSlot1(*harness.m_control));
    REQUIRE(sender.sendDMRVoiceHeader(hostPeerId, streamId, 601U, 1U, 1501U, 2501U));

    for (uint32_t i = 0U; i < 40U; i++) {
        sender.clock(1U);
        harness.network()->clock(1U);
        harness.m_control->clock();
        if (HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO) {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO);
    REQUIRE(harness.network()->rxDMRStreamId(1U) == streamId);
    REQUIRE(harness.network()->resetDMRCount() == 0U);
}

TEST_CASE("DMR host e2e loopback enforces stream lock until active stream terminates", "[dmr][host][control][net][e2e]")
{
    const uint16_t hostPort = reserveLoopbackPort();
    const uint16_t senderPort = reserveLoopbackPort();
    REQUIRE(hostPort != 0U);
    REQUIRE(senderPort != 0U);
    REQUIRE(hostPort != senderPort);

    const uint32_t hostPeerId = 7007U;
    const uint32_t streamA = 0x610101U;
    const uint32_t streamB = 0x610102U;

    DMRHostHarness harness(true, true, hostPort, hostPeerId);
    DMRTestNetwork sender(senderPort, 7008U);

    REQUIRE(harness.network() != nullptr);
    REQUIRE(harness.network()->activateLoopback("127.0.0.1", senderPort));
    REQUIRE(sender.activateLoopback("127.0.0.1", hostPort));

    // Start call on stream A.
    REQUIRE(sender.sendDMRVoiceHeader(hostPeerId, streamA, 400U, 1U, 1301U, 2301U));

    for (uint32_t i = 0U; i < 40U; i++) {
        harness.network()->clock(1U);
        harness.m_control->clock();
        if (HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO) {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO);
    REQUIRE(harness.m_control->getLastSrcId(1U) == 1301U);
    REQUIRE(harness.m_control->getLastDstId(1U) == 2301U);
    REQUIRE(harness.network()->rxDMRStreamId(1U) == streamA);

    // Competing stream B should be ignored while stream A is active and locked.
    REQUIRE(sender.sendDMRVoiceHeader(hostPeerId, streamB, 500U, 1U, 1301U, 2301U));

    for (uint32_t i = 0U; i < 30U; i++) {
        harness.network()->clock(1U);
        harness.m_control->clock();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO);
    REQUIRE(harness.m_control->getLastSrcId(1U) == 1301U);
    REQUIRE(harness.m_control->getLastDstId(1U) == 2301U);
    REQUIRE(harness.network()->rxDMRStreamId(1U) == streamA);

    // End stream A; stream lock should be released.
    REQUIRE(sender.sendDMRTerminator(hostPeerId, streamA, RTP_END_OF_CALL_SEQ, 1U, 1301U, 2301U));

    for (uint32_t i = 0U; i < 50U; i++) {
        harness.network()->clock(1U);
        harness.m_control->clock();
        if (HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_IDLE) {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_IDLE);
    REQUIRE(harness.network()->rxDMRStreamId(1U) == 0U);

    // Now stream B should be admitted after stream A terminates.
    REQUIRE(sender.sendDMRVoiceHeader(hostPeerId, streamB, 502U, 1U, 1301U, 2301U));

    for (uint32_t i = 0U; i < 40U; i++) {
        harness.network()->clock(1U);
        harness.m_control->clock();
        if (HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO) {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO);
    REQUIRE(harness.network()->rxDMRStreamId(1U) == streamB);
}

TEST_CASE("DMR host drops denied streams before receive stream selection", "[dmr][host][control][net][e2e][acl]")
{
    const uint16_t hostPort = reserveLoopbackPort();
    const uint16_t senderPort = reserveLoopbackPort();
    REQUIRE(hostPort != 0U);
    REQUIRE(senderPort != 0U);
    REQUIRE(hostPort != senderPort);

    const uint32_t hostPeerId = 7013U;
    const uint32_t deniedStream = 0x610301U;
    const uint32_t allowedStream = 0x610302U;
    const uint32_t srcId = 5199083U;
    const uint32_t deniedDstId = 8384U;
    const uint32_t allowedDstId = 212U;

    DMRHostHarness harness(true, true, hostPort, hostPeerId, false, true);
    DMRTestNetwork sender(senderPort, 7014U);
    harness.m_tidLookup.addEntry(admissionRule(allowedDstId, 1U, { srcId }));

    REQUIRE(harness.network() != nullptr);
    REQUIRE(harness.network()->activateLoopback("127.0.0.1", senderPort));
    REQUIRE(sender.activateLoopback("127.0.0.1", hostPort));

    REQUIRE(sender.sendDMRVoiceHeader(hostPeerId, deniedStream, 800U, 1U, srcId, deniedDstId));
    REQUIRE(sender.sendDMRVoiceHeader(hostPeerId, allowedStream, 801U, 1U, srcId, allowedDstId));

    for (uint32_t i = 0U; i < 50U; i++) {
        harness.network()->clock(1U);
        harness.m_control->clock();
        if (HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO)
            break;

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO);
    REQUIRE(harness.m_control->getLastSrcId(1U) == srcId);
    REQUIRE(harness.m_control->getLastDstId(1U) == allowedDstId);
    REQUIRE(harness.network()->rxDMRStreamId(1U) == allowedStream);
    REQUIRE(harness.network()->resetDMRCount() == 0U);
}

TEST_CASE("DMR non-authoritative packet admission requires the matching slot permit", "[dmr][host][control][net][e2e][acl][non-authoritative]")
{
    const uint16_t hostPort = reserveLoopbackPort();
    const uint16_t senderPort = reserveLoopbackPort();
    REQUIRE(hostPort != 0U);
    REQUIRE(senderPort != 0U);
    REQUIRE(hostPort != senderPort);

    const uint32_t hostPeerId = 7015U;
    const uint32_t unpermittedStream = 0x610401U;
    const uint32_t mismatchedStream = 0x610402U;
    const uint32_t permittedStream = 0x610403U;
    const uint32_t srcId = 5199083U;
    const uint32_t dstId = 212U;

    DMRHostHarness harness(false, true, hostPort, hostPeerId, false, true);
    DMRTestNetwork sender(senderPort, 7016U);
    harness.m_tidLookup.addEntry(admissionRule(dstId, 1U, { srcId }));

    REQUIRE(harness.network() != nullptr);
    REQUIRE(harness.network()->activateLoopback("127.0.0.1", senderPort));
    REQUIRE(sender.activateLoopback("127.0.0.1", hostPort));

    REQUIRE(sender.sendDMRVoiceHeader(hostPeerId, unpermittedStream, 900U, 1U, srcId, dstId));
    for (uint32_t i = 0U; i < 10U; i++)
        harness.network()->clock(1U);
    REQUIRE(harness.network()->rxDMRStreamId(1U) == 0U);

    harness.m_control->permittedTG(313U, 1U);
    REQUIRE(sender.sendDMRVoiceHeader(hostPeerId, mismatchedStream, 901U, 1U, srcId, dstId));
    for (uint32_t i = 0U; i < 10U; i++)
        harness.network()->clock(1U);
    REQUIRE(harness.network()->rxDMRStreamId(1U) == 0U);

    harness.m_control->permittedTG(dstId, 1U);
    REQUIRE(sender.sendDMRVoiceHeader(hostPeerId, permittedStream, 902U, 1U, srcId, dstId));
    for (uint32_t i = 0U; i < 50U; i++) {
        harness.network()->clock(1U);
        harness.m_control->clock();
        if (HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO);
    REQUIRE(harness.network()->rxDMRStreamId(1U) == permittedStream);
}

TEST_CASE("DMR slot network voice start arms watchdog on the targeted slot", "[dmr][host][control]")
{
    DMRHostHarness harness;
    HostTestHooks::dmrStartNetVoiceCall(*HostTestHooks::dmrSlot1(*harness.m_control), 1001U, 2001U);

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_AUDIO);
    REQUIRE(HostTestHooks::dmrNetworkWatchdog(*HostTestHooks::dmrSlot1(*harness.m_control)).isRunning());
    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot2(*harness.m_control)) == RS_NET_IDLE);
}

TEST_CASE("DMR slot watchdog expiry returns that slot to idle", "[dmr][host][control]")
{
    DMRHostHarness harness;
    HostTestHooks::dmrStartNetVoiceCall(*HostTestHooks::dmrSlot1(*harness.m_control), 1001U, 2001U);

    HostTestHooks::dmrNetworkWatchdog(*HostTestHooks::dmrSlot1(*harness.m_control)).clock(
        expireTimerTicks(HostTestHooks::dmrNetworkWatchdog(*HostTestHooks::dmrSlot1(*harness.m_control))));
    HostTestHooks::dmrSlot1(*harness.m_control)->clock();

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_IDLE);
}

TEST_CASE("DMR permittedTG only affects the targeted slot", "[dmr][host][control]")
{
    DMRHostHarness harness(false);

    harness.m_control->permittedTG(2001U, 1U);

    REQUIRE(HostTestHooks::dmrPermittedDstId(*HostTestHooks::dmrSlot1(*harness.m_control)) == 2001U);
    REQUIRE(HostTestHooks::dmrPermittedDstId(*HostTestHooks::dmrSlot2(*harness.m_control)) == 0U);
}

TEST_CASE("DMR clearRFReject only clears the targeted slot", "[dmr][host][control][rf]")
{
    DMRHostHarness harness;
    HostTestHooks::dmrSetRFRejected(*HostTestHooks::dmrSlot1(*harness.m_control));
    HostTestHooks::dmrSetRFRejected(*HostTestHooks::dmrSlot2(*harness.m_control));

    harness.m_control->clearRFReject(1U);

    REQUIRE(HostTestHooks::dmrRFState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_RF_LISTENING);
    REQUIRE(HostTestHooks::dmrRFState(*HostTestHooks::dmrSlot2(*harness.m_control)) == RS_RF_REJECTED);
}

TEST_CASE("DMR slot rejects mismatched network traffic while RF hang is active", "[dmr][host][control][rf]")
{
    DMRHostHarness harness;
    HostTestHooks::dmrSetRFHang(*HostTestHooks::dmrSlot1(*harness.m_control), 3001U, 4001U);

    HostTestHooks::dmrStartNetVoiceCall(*HostTestHooks::dmrSlot1(*harness.m_control), 1001U, 2001U);

    REQUIRE(HostTestHooks::dmrNetState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_NET_IDLE);
}

TEST_CASE("DMR network watchdog expiry preserves RF steering until RF hang expiry", "[dmr][host][control][rf-steering]")
{
    DMRHostHarness harness;
    dmr::Slot* slot = HostTestHooks::dmrSlot1(*harness.m_control);
    HostTestHooks::dmrSetRFHang(*slot, 3001U, 4001U);

    HostTestHooks::dmrStartNetVoiceCall(*slot, 1001U, 4001U);

    REQUIRE(HostTestHooks::dmrNetState(*slot) == RS_NET_AUDIO);
    REQUIRE(HostTestHooks::dmrRFTGHang(*slot).isRunning());

    HostTestHooks::dmrNetworkWatchdog(*slot).clock(expireTimerTicks(HostTestHooks::dmrNetworkWatchdog(*slot)));
    slot->clock();

    REQUIRE(HostTestHooks::dmrNetState(*slot) == RS_NET_IDLE);
    REQUIRE(HostTestHooks::dmrRFLastDstId(*slot) == 4001U);
    REQUIRE(HostTestHooks::dmrRFTGHang(*slot).isRunning());

    HostTestHooks::dmrRFTGHang(*slot).clock(expireTimerTicks(HostTestHooks::dmrRFTGHang(*slot)));
    slot->clock();

    REQUIRE(HostTestHooks::dmrRFLastDstId(*slot) == 0U);
    REQUIRE_FALSE(HostTestHooks::dmrRFTGHang(*slot).isRunning());
}

TEST_CASE("DMR RF traffic preempts only a different active network talkgroup", "[dmr][host][control][rf-steering]")
{
    DMRHostHarness harness;
    dmr::Slot* slot = HostTestHooks::dmrSlot1(*harness.m_control);

    HostTestHooks::dmrStartNetVoiceCall(*slot, 1001U, 2001U);
    REQUIRE_FALSE(HostTestHooks::dmrStartRFVoiceCall(*slot, 1002U, 2001U));
    REQUIRE(HostTestHooks::dmrNetState(*slot) == RS_NET_AUDIO);

    REQUIRE(HostTestHooks::dmrStartRFVoiceCall(*slot, 1002U, 2002U));
    REQUIRE(HostTestHooks::dmrRFState(*slot) == RS_RF_AUDIO);
    REQUIRE(HostTestHooks::dmrNetState(*slot) == RS_NET_IDLE);
}

TEST_CASE("DMR processFrame accepts a synthetic RF voice call on the targeted slot", "[dmr][host][control][rf]")
{
    DMRHostHarness harness;

    REQUIRE(HostTestHooks::dmrStartRFVoiceCall(*HostTestHooks::dmrSlot1(*harness.m_control), 1001U, 2001U));
    REQUIRE(HostTestHooks::dmrRFState(*HostTestHooks::dmrSlot1(*harness.m_control)) == RS_RF_AUDIO);
    REQUIRE(harness.m_control->getLastDstId(1U) == 2001U);
}

TEST_CASE("DMR RF voice enforces strapped talkgroup encryption",
    "[dmr][host][control][rf][strapping]")
{
    constexpr uint32_t SOURCE_ID = 1001U;
    constexpr uint32_t TALK_GROUP = 2001U;

    SECTION("clear voice is rejected") {
        DMRHostHarness harness;
        dmr::Slot* slot = HostTestHooks::dmrSlot1(*harness.m_control);
        harness.m_tidLookup.addEntry(TALK_GROUP, 1U, true, false, false,
            lookups::TG_STRAPPING_STRAPPED);

        REQUIRE(HostTestHooks::dmrStartRFVoiceCall(*slot, SOURCE_ID, TALK_GROUP));
        CHECK_FALSE(HostTestHooks::dmrProcessRFVoiceSync(*slot));
        CHECK(HostTestHooks::dmrRFState(*slot) == RS_RF_REJECTED);
    }

    SECTION("encrypted voice is accepted") {
        DMRHostHarness harness;
        dmr::Slot* slot = HostTestHooks::dmrSlot1(*harness.m_control);
        harness.m_tidLookup.addEntry(TALK_GROUP, 1U, true, false, false,
            lookups::TG_STRAPPING_STRAPPED);

        REQUIRE(HostTestHooks::dmrStartRFVoiceCall(*slot, SOURCE_ID, TALK_GROUP, true, true));
        CHECK(HostTestHooks::dmrProcessRFVoiceSync(*slot));
        CHECK(HostTestHooks::dmrRFState(*slot) == RS_RF_AUDIO);
    }
}

TEST_CASE("DMR controller enforces TG admission without applying it to private calls", "[dmr][host][control][rf][talkgroup-admission]")
{
    SECTION("restricted group traffic is rejected") {
        DMRHostHarness harness(true, false, 0U, 1U, false, true);
        dmr::Slot* slot = HostTestHooks::dmrSlot1(*harness.m_control);
        harness.m_tidLookup.addEntry(admissionRule(2001U, 1U, { 1002U }));

        REQUIRE_FALSE(HostTestHooks::dmrStartRFVoiceCall(*slot, 1001U, 2001U, true));
        REQUIRE(HostTestHooks::dmrRFState(*slot) == RS_RF_REJECTED);
    }

    SECTION("admitted group traffic is accepted") {
        DMRHostHarness harness(true, false, 0U, 1U, false, true);
        dmr::Slot* slot = HostTestHooks::dmrSlot1(*harness.m_control);
        harness.m_tidLookup.addEntry(admissionRule(2001U, 1U, { 1001U }));

        REQUIRE(HostTestHooks::dmrStartRFVoiceCall(*slot, 1001U, 2001U, true));
        REQUIRE(HostTestHooks::dmrRFState(*slot) == RS_RF_AUDIO);
    }

    SECTION("private traffic bypasses talkgroup admission") {
        DMRHostHarness harness(true, false, 0U, 1U, false, true);
        dmr::Slot* slot = HostTestHooks::dmrSlot1(*harness.m_control);

        REQUIRE(HostTestHooks::dmrStartRFVoiceCall(*slot, 1001U, 2001U, false));
        REQUIRE(HostTestHooks::dmrRFState(*slot) == RS_RF_AUDIO);
    }
}

TEST_CASE("DMR Tier III re-key on a retained payload channel recreates its grant", "[dmr][tier3][host][control][rf]")
{
    DMRHostHarness harness;
    REQUIRE(harness.m_chLookup.initializeRFCh(101U));
    HostTestHooks::dmrEnableTier3(*harness.m_control, 101U, 1U);

    dmr::Slot* payload = HostTestHooks::dmrSlot2(*harness.m_control);
    REQUIRE(HostTestHooks::dmrStartRFVoiceCall(*payload, 1001U, 2001U));
    CHECK(HostTestHooks::dmrIsGranted(*payload, 2001U));
    CHECK(HostTestHooks::dmrPayloadDstId(*payload) == 2001U);

    uint8_t terminator[dmr::defines::DMR_FRAME_LENGTH_BYTES + 2U] = { 0U };
    terminator[0U] = modem::TAG_DATA;
    terminator[1U] = dmr::defines::SYNC_DATA | dmr::defines::DataType::TERMINATOR_WITH_LC;
    buildDMRTerminatorPayload(terminator + 2U, 1001U, 2001U, true);
    REQUIRE(payload->processFrame(terminator, sizeof(terminator)));
    CHECK_FALSE(HostTestHooks::dmrIsGranted(*payload, 2001U));
    CHECK(HostTestHooks::dmrPayloadDstId(*payload) == 0U);

    // Some subscribers remain on the payload channel during hangtime and
    // begin transmitting without another RAND request on the TSCC.
    REQUIRE(HostTestHooks::dmrStartRFVoiceCall(*payload, 1002U, 2001U));
    CHECK(HostTestHooks::dmrIsGranted(*payload, 2001U));
    CHECK(HostTestHooks::dmrPayloadDstId(*payload) == 2001U);

    terminator[0U] = modem::TAG_DATA;
    terminator[1U] = dmr::defines::SYNC_DATA | dmr::defines::DataType::TERMINATOR_WITH_LC;
    buildDMRTerminatorPayload(terminator + 2U, 1002U, 2001U, true);
    REQUIRE(payload->processFrame(terminator, sizeof(terminator)));
    CHECK_FALSE(HostTestHooks::dmrIsGranted(*payload, 2001U));
    CHECK(HostTestHooks::dmrPayloadDstId(*payload) == 0U);
}

TEST_CASE("DMR Tier III OACSU grants only after the called unit accepts",
    "[dmr][tier3][host][control][u2u][oacsu]")
{
    DMRHostHarness harness;
    constexpr uint32_t CALLER_ID = 1001U;
    constexpr uint32_t CALLED_ID = 1002U;

    REQUIRE(harness.m_chLookup.initializeRFCh(101U));
    HostTestHooks::dmrEnableTier3(*harness.m_control, 101U, 1U);
    dmr::Slot* tscc = HostTestHooks::dmrSlot1(*harness.m_control);
    HostTestHooks::dmrRegisterUnit(*tscc, CALLER_ID);
    HostTestHooks::dmrRegisterUnit(*tscc, CALLED_ID);

    HostTestHooks::dmrBeginU2UOACSU(*tscc, CALLER_ID, CALLED_ID, 4U);
    CHECK(HostTestHooks::dmrPendingU2UOACSU(*tscc) == 1U);
    CHECK_FALSE(HostTestHooks::dmrIsGranted(*tscc, CALLED_ID));

    REQUIRE(HostTestHooks::dmrRespondU2UOACSU(*tscc, CALLED_ID, CALLER_ID, true));
    CHECK(HostTestHooks::dmrPendingU2UOACSU(*tscc) == 0U);
    CHECK(HostTestHooks::dmrIsGranted(*tscc, CALLED_ID));
    CHECK_FALSE(HostTestHooks::dmrIsGroupGrant(*tscc, CALLED_ID));
}

TEST_CASE("DMR Tier III OACSU rejection and cancellation do not create grants",
    "[dmr][tier3][host][control][u2u][oacsu]")
{
    DMRHostHarness harness;
    constexpr uint32_t CALLER_ID = 1001U;
    constexpr uint32_t CALLED_ID = 1002U;

    REQUIRE(harness.m_chLookup.initializeRFCh(101U));
    HostTestHooks::dmrEnableTier3(*harness.m_control, 101U, 1U);
    dmr::Slot* tscc = HostTestHooks::dmrSlot1(*harness.m_control);
    HostTestHooks::dmrRegisterUnit(*tscc, CALLER_ID);
    HostTestHooks::dmrRegisterUnit(*tscc, CALLED_ID);

    HostTestHooks::dmrBeginU2UOACSU(*tscc, CALLER_ID, CALLED_ID);
    REQUIRE(HostTestHooks::dmrRespondU2UOACSU(*tscc, CALLED_ID, CALLER_ID, false));
    CHECK_FALSE(HostTestHooks::dmrIsGranted(*tscc, CALLED_ID));

    HostTestHooks::dmrBeginU2UOACSU(*tscc, CALLER_ID, CALLED_ID);
    REQUIRE(HostTestHooks::dmrCancelU2UOACSU(*tscc, CALLER_ID));
    CHECK(HostTestHooks::dmrPendingU2UOACSU(*tscc) == 0U);
    CHECK_FALSE(HostTestHooks::dmrIsGranted(*tscc, CALLED_ID));
}

TEST_CASE("DMR Tier III OACSU prevents competing private-call transactions",
    "[dmr][tier3][host][control][u2u][oacsu]")
{
    DMRHostHarness harness;
    constexpr uint32_t FIRST_CALLER_ID = 1001U;
    constexpr uint32_t SECOND_CALLER_ID = 1002U;
    constexpr uint32_t CALLED_ID = 1003U;
    constexpr uint32_t OTHER_CALLED_ID = 1004U;

    REQUIRE(harness.m_chLookup.initializeRFCh(101U));
    HostTestHooks::dmrEnableTier3(*harness.m_control, 101U, 1U);
    dmr::Slot* tscc = HostTestHooks::dmrSlot1(*harness.m_control);

    REQUIRE(HostTestHooks::dmrBeginU2UOACSU(*tscc, FIRST_CALLER_ID, CALLED_ID));
    CHECK_FALSE(HostTestHooks::dmrBeginU2UOACSU(*tscc, SECOND_CALLER_ID, CALLED_ID));
    CHECK_FALSE(HostTestHooks::dmrBeginU2UOACSU(*tscc, FIRST_CALLER_ID, OTHER_CALLED_ID));
    CHECK(HostTestHooks::dmrPendingU2UOACSU(*tscc) == 1U);
    CHECK_FALSE(HostTestHooks::dmrIsGranted(*tscc, CALLED_ID));
    CHECK_FALSE(HostTestHooks::dmrIsGranted(*tscc, OTHER_CALLED_ID));
}

TEST_CASE("DMR rfTGHang expiry ends active RF call and returns slot to listening", "[dmr][host][control][rf]")
{
    DMRHostHarness harness;
    dmr::Slot* slot = HostTestHooks::dmrSlot1(*harness.m_control);

    REQUIRE(HostTestHooks::dmrStartRFVoiceCall(*slot, 1001U, 2001U));
    REQUIRE(HostTestHooks::dmrRFState(*slot) == RS_RF_AUDIO);

    HostTestHooks::dmrRFTGHang(*slot).start();
    HostTestHooks::dmrRFTGHang(*slot).clock(expireTimerTicks(HostTestHooks::dmrRFTGHang(*slot)));
    slot->clock();

    REQUIRE(HostTestHooks::dmrRFState(*slot) == RS_RF_LISTENING);
    REQUIRE_FALSE(HostTestHooks::dmrRFTGHang(*slot).isRunning());
    REQUIRE_FALSE(HostTestHooks::dmrRFLossWatchdog(*slot).isRunning());
}

TEST_CASE("DMR active RF traffic refreshes loss watchdog and recovers RF state", "[dmr][host][control][rf]")
{
    DMRHostHarness harness;
    dmr::Slot* slot = HostTestHooks::dmrSlot1(*harness.m_control);

    REQUIRE(HostTestHooks::dmrStartRFVoiceCall(*slot, 1101U, 2101U));
    REQUIRE(HostTestHooks::dmrRFState(*slot) == RS_RF_AUDIO);
    REQUIRE(HostTestHooks::dmrRFLossWatchdog(*slot).isRunning());

    HostTestHooks::dmrRFTGHang(*slot).setTimeout(0U);
    HostTestHooks::dmrRFLossWatchdog(*slot).stop();
    REQUIRE_FALSE(HostTestHooks::dmrRFLossWatchdog(*slot).isRunning());

    REQUIRE(HostTestHooks::dmrStartRFVoiceCall(*slot, 1101U, 2101U));
    REQUIRE(HostTestHooks::dmrRFLossWatchdog(*slot).isRunning());

    HostTestHooks::dmrRFLossWatchdog(*slot).clock(expireTimerTicks(HostTestHooks::dmrRFLossWatchdog(*slot)));
    slot->clock();

    REQUIRE(HostTestHooks::dmrRFState(*slot) == RS_RF_LISTENING);
    REQUIRE_FALSE(HostTestHooks::dmrRFLossWatchdog(*slot).isRunning());
}

TEST_CASE("DMR incomplete RF late-entry voice recovers through loss watchdog", "[dmr][host][control][rf]")
{
    DMRHostHarness harness;
    dmr::Slot* slot = HostTestHooks::dmrSlot1(*harness.m_control);
    uint8_t frame[dmr::defines::DMR_FRAME_LENGTH_BYTES + 2U] = { 0U };

    frame[0U] = modem::TAG_DATA;
    frame[1U] = dmr::defines::SYNC_VOICE;
    buildDMRVoiceSyncPayload(frame + 2U);

    REQUIRE_FALSE(slot->processFrame(frame, sizeof(frame)));
    REQUIRE(HostTestHooks::dmrRFState(*slot) == RS_RF_LATE_ENTRY);
    REQUIRE(HostTestHooks::dmrRFLossWatchdog(*slot).isRunning());

    HostTestHooks::dmrRFLossWatchdog(*slot).clock(expireTimerTicks(HostTestHooks::dmrRFLossWatchdog(*slot)));
    slot->clock();

    REQUIRE(HostTestHooks::dmrRFState(*slot) == RS_RF_LISTENING);
    REQUIRE_FALSE(HostTestHooks::dmrRFLossWatchdog(*slot).isRunning());
}

TEST_CASE("DMR incomplete RF data sequence recovers through loss watchdog", "[dmr][host][control][rf]")
{
    DMRHostHarness harness;
    dmr::Slot* slot = HostTestHooks::dmrSlot1(*harness.m_control);
    uint8_t frame[dmr::defines::DMR_FRAME_LENGTH_BYTES + 2U] = { 0U };

    frame[0U] = modem::TAG_DATA;
    frame[1U] = dmr::defines::SYNC_DATA | dmr::defines::DataType::DATA_HEADER;
    buildDMRDataHeaderPayload(frame + 2U, 1201U, 2201U, 1U);

    REQUIRE(slot->processFrame(frame, sizeof(frame)));
    REQUIRE(HostTestHooks::dmrRFState(*slot) == RS_RF_DATA);
    REQUIRE(HostTestHooks::dmrRFLossWatchdog(*slot).isRunning());

    HostTestHooks::dmrRFLossWatchdog(*slot).clock(expireTimerTicks(HostTestHooks::dmrRFLossWatchdog(*slot)));
    slot->clock();

    REQUIRE(HostTestHooks::dmrRFState(*slot) == RS_RF_LISTENING);
    REQUIRE_FALSE(HostTestHooks::dmrRFLossWatchdog(*slot).isRunning());
}

TEST_CASE("DMR grant authority follows configuration and FNE availability",
    "[dmr][host][control][grant-authority]")
{
    DMRHostHarness delegated(false, true);
    dmr::Slot* delegatedSlot = HostTestHooks::dmrSlot1(*delegated.m_control);
    REQUIRE(delegatedSlot->isGrantAuthoritative());

    delegated.network()->activateForTest();
    REQUIRE_FALSE(delegatedSlot->isGrantAuthoritative());

    DMRHostHarness local(true, true);
    local.network()->activateForTest();
    dmr::Slot* localSlot = HostTestHooks::dmrSlot1(*local.m_control);
    REQUIRE(localSlot->isGrantAuthoritative());
}

TEST_CASE("DMR frames wait for complete modem space", "[dmr][host][control][queue][pacing]")
{
    const uint32_t frameLength = dmr::defines::DMR_FRAME_LENGTH_BYTES + 2U;
    uint8_t frame[dmr::defines::DMR_FRAME_LENGTH_BYTES + 2U] = { 0U };
    frame[0U] = modem::TAG_DATA;

    for (uint32_t slotNo = 1U; slotNo <= 2U; slotNo++) {
        DYNAMIC_SECTION("slot " << slotNo) {
            DMRHostHarness harness;
            HostTestHooks::dmrAddFrame(*harness.m_control, slotNo, frame);
            REQUIRE(harness.m_control->peekFrameLength(slotNo) == frameLength);

            HostTestHooks::modemSetDMRSpace(harness.m_modem, slotNo, frameLength - 1U);
            const bool insufficient = slotNo == 1U ? harness.m_modem.hasDMRSpace1() : harness.m_modem.hasDMRSpace2();
            REQUIRE_FALSE(insufficient);
            CHECK(harness.m_control->peekFrameLength(slotNo) == frameLength);

            HostTestHooks::modemSetDMRSpace(harness.m_modem, slotNo, frameLength);
            const bool sufficient = slotNo == 1U ? harness.m_modem.hasDMRSpace1() : harness.m_modem.hasDMRSpace2();
            REQUIRE(sufficient);

            uint8_t out[dmr::defines::DMR_FRAME_LENGTH_BYTES + 2U] = { 0U };
            REQUIRE(harness.m_control->getFrame(slotNo, out) == frameLength);
            const bool written = slotNo == 1U ? harness.m_modem.writeDMRFrame1(out, frameLength) : harness.m_modem.writeDMRFrame2(out, frameLength);
            REQUIRE(written);
            CHECK(harness.m_control->peekFrameLength(slotNo) == 0U);
            CHECK((slotNo == 1U ? harness.m_modem.getDMRSpace1() : harness.m_modem.getDMRSpace2()) == 0U);
        }
    }
}

TEST_CASE("DMR FNE grant responses are rebuilt with local channel assignments",
    "[dmr][host][control][grant-response]")
{
    constexpr uint32_t CHANNEL_NO = 101U;
    constexpr uint32_t SOURCE_ID = 1001U;
    constexpr uint32_t DESTINATION_ID = 2001U;

    SECTION("group grant") {
        DMRHostHarness harness(false, true);
        harness.network()->activateForTest();
        REQUIRE(harness.m_chLookup.initializeRFCh(CHANNEL_NO));
        harness.m_tidLookup.addEntry(admissionRule(DESTINATION_ID, 2U, { SOURCE_ID }));
        HostTestHooks::dmrEnableTier3(*harness.m_control, CHANNEL_NO, 1U, true);
        dmr::Slot* tscc = HostTestHooks::dmrSlot1(*harness.m_control);

        HostTestHooks::dmrProcessNetworkGrant(*tscc, SOURCE_ID, DESTINATION_ID, true, true);

        CHECK(HostTestHooks::dmrIsGranted(*tscc, DESTINATION_ID));
        CHECK(HostTestHooks::dmrIsGroupGrant(*tscc, DESTINATION_ID));
    }

    SECTION("private grant") {
        DMRHostHarness harness(false, true);
        harness.network()->activateForTest();
        REQUIRE(harness.m_chLookup.initializeRFCh(CHANNEL_NO));
        HostTestHooks::dmrEnableTier3(*harness.m_control, CHANNEL_NO, 1U, true);
        dmr::Slot* tscc = HostTestHooks::dmrSlot1(*harness.m_control);
        HostTestHooks::dmrRegisterUnit(*tscc, DESTINATION_ID);

        HostTestHooks::dmrProcessNetworkGrant(*tscc, SOURCE_ID, DESTINATION_ID, false);

        CHECK(HostTestHooks::dmrIsGranted(*tscc, DESTINATION_ID));
        CHECK_FALSE(HostTestHooks::dmrIsGroupGrant(*tscc, DESTINATION_ID));
    }

    SECTION("allocation failure releases the FNE grant") {
        DMRHostHarness harness(false, true);
        harness.network()->activateForTest();
        REQUIRE(harness.m_chLookup.initializeRFCh(CHANNEL_NO));
        harness.m_tidLookup.addEntry(admissionRule(DESTINATION_ID, 2U, { SOURCE_ID }));
        HostTestHooks::dmrEnableTier3(*harness.m_control, CHANNEL_NO, 1U, true);
        dmr::Slot* tscc = HostTestHooks::dmrSlot1(*harness.m_control);
        REQUIRE(HostTestHooks::dmrSeedGrant(*tscc, CHANNEL_NO, 2U, 3001U, 4001U));
        HostTestHooks::dmrProcessNetworkGrant(*tscc, SOURCE_ID, DESTINATION_ID, true);

        CHECK_FALSE(HostTestHooks::dmrIsGranted(*tscc, DESTINATION_ID));
    }
}

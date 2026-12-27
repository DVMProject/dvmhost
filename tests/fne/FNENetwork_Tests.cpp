// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Test Suite
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Bryan Biedenkapp, N2PLL
 *
 */

#include <catch2/catch_test_macros.hpp>

#include "fne/FNETestHooks.h"
#include "fne/CryptoContainer.h"
#include "fne/HostFNE.h"
#include "fne/network/callhandler/TagAnalogData.h"
#include "fne/network/callhandler/TagP25Data.h"
#include "fne/network/callhandler/TagDMRData.h"
#include "fne/network/callhandler/packetdata/DMRPacketData.h"
#include "common/dmr/data/DataHeader.h"
#include "fne/network/callhandler/packetdata/P25PacketData.h"
#include "common/p25/P25Defines.h"
#include "common/p25/data/DataHeader.h"
#include "common/p25/kmm/KMMModifyKey.h"
#include "common/network/BaseNetwork.h"
#include "fne/network/UnitRouteRegistry.h"
#include "common/analog/AnalogDefines.h"
#include "common/BitManipulation.h"
#include "common/lookups/AffiliationLookup.h"
#include "common/lookups/PeerListLookup.h"
#include "common/lookups/RadioIdLookup.h"
#include "common/lookups/TalkgroupRulesLookup.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <iostream>
#include <sstream>
#include "common/Log.h"
#include <string>
#include <unordered_map>
#include <vector>

// ---------------------------------------------------------------------------
//  Constants
// ---------------------------------------------------------------------------

/** @brief Length in bytes of the command prefix added by TrafficNetwork::writePeerCommand(). */
constexpr uint32_t FNE_COMMAND_PREFIX_LENGTH = 6U;

// ---------------------------------------------------------------------------
//  Class Declaration
// ---------------------------------------------------------------------------

/**
 * @brief Test harness for FNE network tests.
 */
class FNEHarness {
public:
    /**
     * @brief Initializes a new instance of the FNEHarness class.
     */
    FNEHarness() :
        configFile("fne-test.yml"),
        host(configFile),
        radios("", 0U, true, false),
        talkgroups("", 0U, true, false),
        traffic(&host, "127.0.0.1", 62031U, 999999U, "test-password", "test-fne",
            false, false, false, false, true, true, true, true, true,
            0U, false, true, true, true, 5U, 10U, 2U),
        metadata(&host, &traffic, "127.0.0.1", 62032U, 2U)
    {
        traffic.setLookups(&radios, nullptr, &talkgroups, nullptr, nullptr, nullptr);
    }
    /**
     * @brief Finalizes a instance of the FNEHarness class.
     */
    ~FNEHarness()
    {
        FNETestHooks::clearPeerWriteCapture(traffic);
        FNETestHooks::clearPeerPayloadWrite(traffic);
        FNETestHooks::clearMetadataWriteCapture(metadata);
        FNETestHooks::clearSubscriberOperationProxyWrite(traffic);
        FNETestHooks::clearPeers(traffic);
    }

    /**
     * @brief Creates a MULTI_KEY_REQ fixture with no key material.
     * @param rid Source radio ID.
     * @param algId Algorithm for all requested TEKs.
     * @param kids IDs to encode, including invalid lists for boundary tests.
     * @returns Network payload with the standard KMM prefix.
     */
    static std::vector<uint8_t> makeTEKBatch(uint32_t rid, uint8_t algId, const std::vector<uint16_t>& kids)
    {
        p25::kmm::KeysetItem keyset;
        keyset.algId(algId);
        for (uint16_t kid : kids) {
            p25::kmm::KeyItem item;
            item.kId(kid);
            keyset.push_back(item);
        }

        p25::kmm::KMMModifyKey command;
        command.setSrcLLId(rid);
        command.setAlgId(algId);
        command.setKeysetItem(keyset);
        std::vector<uint8_t> packet(11U + command.fullLength(), 0U);
        command.encode(packet.data() + 11U);
        return packet;
    }

    std::string configFile;
    HostFNE host;
    lookups::RadioIdLookup radios;
    lookups::TalkgroupRulesLookup talkgroups;
    network::TrafficNetwork traffic;
    network::MetadataNetwork metadata;
};

TEST_CASE("FNE active talkgroup updates encode encryption strapping flags",
    "[fne][network][talkgroups][strapping]")
{
    constexpr uint32_t PEER_ID = 1001U;
    constexpr uint32_t STREAM_ID = 0x12345678U;
    constexpr uint32_t SELECTABLE_TG = 0x010203U;
    constexpr uint32_t STRAPPED_TG = 0x040506U;
    constexpr uint32_t CLEAR_TG = 0x070809U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, PEER_ID, network::NET_STAT_RUNNING, true);
    harness.talkgroups.sendTalkgroups(true);
    harness.talkgroups.addEntry(SELECTABLE_TG, 1U, true, false, false,
        lookups::TG_STRAPPING_SELECTABLE);
    harness.talkgroups.addEntry(STRAPPED_TG, 2U, true, true, false,
        lookups::TG_STRAPPING_STRAPPED);
    harness.talkgroups.addEntry(CLEAR_TG, 1U, true, false, false,
        lookups::TG_STRAPPING_CLEAR);
    lookups::TalkgroupRuleGroupVoice clearRule = harness.talkgroups.find(CLEAR_TG, 1U);
    lookups::TalkgroupRuleConfig clearConfig = clearRule.config();
    clearConfig.preferred({ PEER_ID + 1U });
    clearRule.config(clearConfig);
    harness.talkgroups.addEntry(clearRule);

    std::vector<uint8_t> payload;
    uint8_t function = network::NET_FUNC::ILLEGAL;
    uint8_t subFunction = network::NET_SUBFUNC::NOP;
    FNETestHooks::capturePeerPayloadWrite(harness.traffic, payload, function, subFunction);

    FNETestHooks::writeActiveTalkgroups(harness.traffic, PEER_ID, STREAM_ID);

    REQUIRE(function == network::NET_FUNC::MASTER);
    REQUIRE(subFunction == network::NET_SUBFUNC::MASTER_SUBFUNC_ACTIVE_TGS);
    REQUIRE(payload.size() == FNE_COMMAND_PREFIX_LENGTH + 4U + (3U * 5U));
    const uint32_t talkgroupCount = GET_UINT32(payload.data(), FNE_COMMAND_PREFIX_LENGTH);
    REQUIRE(talkgroupCount == 3U);

    const uint32_t selectableOffset = FNE_COMMAND_PREFIX_LENGTH + 4U;
    const uint32_t selectableTG = GET_UINT32(payload.data(), selectableOffset);
    REQUIRE(selectableTG == SELECTABLE_TG);
    REQUIRE(payload[selectableOffset + 4U] == 0x01U);

    const uint32_t strappedOffset = selectableOffset + 5U;
    const uint32_t strappedTG = GET_UINT32(payload.data(), strappedOffset);
    REQUIRE(strappedTG == STRAPPED_TG);
    REQUIRE(payload[strappedOffset + 4U] == 0x62U);

    const uint32_t clearOffset = strappedOffset + 5U;
    const uint32_t clearTG = GET_UINT32(payload.data(), clearOffset);
    REQUIRE(clearTG == CLEAR_TG);
    REQUIRE(payload[clearOffset + 4U] == 0x91U);
}

TEST_CASE("FNE metadata returns subscriber operation and P25 status results",
    "[fne][metadata][subscriber-operations]")
{
    constexpr uint32_t CONSOLE_PEER_ID = 1001U;
    constexpr uint32_t RADIO_PEER_ID = 2001U;
    constexpr uint32_t SUBSCRIBER_ID = 123456U;

    FNEHarness harness;
    network::FNEPeerConnection& console = FNETestHooks::addPeer(
        harness.traffic, CONSOLE_PEER_ID, network::NET_STAT_RUNNING, true);
    console.peerClass(network::PEER_CONN_CLASS_CONSOLE);

    const uint64_t operationId = harness.traffic.subscriberOperations().start(
        network::SubscriberOperationStore::Protocol::P25,
        network::SubscriberOperationStore::Kind::STATUS_QUERY, SUBSCRIBER_ID, RADIO_PEER_ID);
    REQUIRE(operationId != 0U);
    REQUIRE(harness.traffic.subscriberOperations().addP25Status(
        SUBSCRIBER_ID, RADIO_PEER_ID, 0x1234U));

    std::vector<uint8_t> responsePayload;
    uint8_t responseFunction = network::NET_FUNC::ILLEGAL;
    uint8_t responseSubFunction = network::NET_SUBFUNC::NOP;
    FNETestHooks::capturePeerPayloadWrite(harness.traffic, responsePayload,
        responseFunction, responseSubFunction);

    json::object operationRequest = json::object();
    operationRequest["operationId"].set<uint64_t>(operationId);
    const std::string operationJson = json::value(operationRequest).serialize();
    std::vector<uint8_t> requestPayload(11U + operationJson.length(), 0U);
    ::memcpy(requestPayload.data() + 11U, operationJson.data(), operationJson.length());

    FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::SUBSCRIBER_OP, network::NET_SUBFUNC::SUBSCRIBER_OP_OPERATION,
        CONSOLE_PEER_ID, requestPayload);

    REQUIRE(responsePayload.size() > FNE_COMMAND_PREFIX_LENGTH + 11U);
    CHECK(responseFunction == network::NET_FUNC::SUBSCRIBER_OP);
    CHECK(responseSubFunction == network::NET_SUBFUNC::SUBSCRIBER_OP_OPERATION);
    json::value operationResponseValue;
    REQUIRE(json::parse(operationResponseValue,
        std::string(reinterpret_cast<const char*>(responsePayload.data() + FNE_COMMAND_PREFIX_LENGTH + 11U),
            responsePayload.size() - FNE_COMMAND_PREFIX_LENGTH - 11U))
                .empty());
    REQUIRE(operationResponseValue.is<json::object>());
    json::object& operationResponse = operationResponseValue.get<json::object>();
    CHECK(operationResponse["found"].get<bool>());
    CHECK(operationResponse["operationId"].get<uint64_t>() == operationId);
    CHECK(operationResponse["state"].get<std::string>() == "succeeded");
    CHECK(operationResponse["resultValue"].get<uint32_t>() == 0x1234U);
    REQUIRE(operationResponse["operations"].is<json::array>());
    json::array& operations = operationResponse["operations"].get<json::array>();
    REQUIRE(operations.size() == 1U);
    REQUIRE(operations[0U].is<json::object>());
    CHECK(operations[0U].get<json::object>()["operationId"].get<uint64_t>() == operationId);

    json::object historyRequest = json::object();
    const std::string historyJson = json::value(historyRequest).serialize();
    requestPayload.assign(11U + historyJson.length(), 0U);
    ::memcpy(requestPayload.data() + 11U, historyJson.data(), historyJson.length());
    responsePayload.clear();

    FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::SUBSCRIBER_OP, network::NET_SUBFUNC::SUBSCRIBER_OP_OPERATION,
        CONSOLE_PEER_ID, requestPayload);

    REQUIRE(responsePayload.size() > 11U);
    json::value historyResponseValue;
    REQUIRE(json::parse(historyResponseValue,
        std::string(reinterpret_cast<const char*>(responsePayload.data() + FNE_COMMAND_PREFIX_LENGTH + 11U),
            responsePayload.size() - FNE_COMMAND_PREFIX_LENGTH - 11U))
                .empty());
    REQUIRE(historyResponseValue.is<json::object>());
    json::object& historyResponse = historyResponseValue.get<json::object>();
    CHECK(historyResponse["found"].get<bool>());
    REQUIRE(historyResponse["operations"].is<json::array>());
    REQUIRE(historyResponse["operations"].get<json::array>().size() == 1U);

    json::object statusRequest = json::object();
    statusRequest["subscriberId"].set<uint32_t>(SUBSCRIBER_ID);
    const std::string statusJson = json::value(statusRequest).serialize();
    requestPayload.assign(11U + statusJson.length(), 0U);
    ::memcpy(requestPayload.data() + 11U, statusJson.data(), statusJson.length());
    responsePayload.clear();

    FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::SUBSCRIBER_OP, network::NET_SUBFUNC::SUBSCRIBER_OP_P25_STATUS,
        CONSOLE_PEER_ID, requestPayload);

    REQUIRE(responsePayload.size() > 11U);
    CHECK(responseSubFunction == network::NET_SUBFUNC::SUBSCRIBER_OP_P25_STATUS);
    json::value statusResponseValue;
    REQUIRE(json::parse(statusResponseValue,
        std::string(reinterpret_cast<const char*>(responsePayload.data() + FNE_COMMAND_PREFIX_LENGTH + 11U),
            responsePayload.size() - FNE_COMMAND_PREFIX_LENGTH - 11U))
                .empty());
    REQUIRE(statusResponseValue.is<json::object>());
    json::object& statusResponse = statusResponseValue.get<json::object>();
    CHECK(statusResponse["found"].get<bool>());
    CHECK(statusResponse["subscriberId"].get<uint32_t>() == SUBSCRIBER_ID);
    CHECK(statusResponse["status"].get<uint16_t>() == 0x1234U);
    CHECK(statusResponse["solicited"].get<bool>());
}

TEST_CASE("FNE metadata proxies subscriber operation queries and correlates responses",
    "[fne][metadata][subscriber-operations][proxy]")
{
    constexpr uint32_t CONSOLE_PEER_ID = 1001U;
    constexpr uint64_t OPERATION_ID = 0x0012030405060708ULL;
    constexpr uint32_t TARGET_ID = 123456U;
    constexpr uint32_t RADIO_PEER_ID = 2001U;

    FNEHarness harness;
    network::FNEPeerConnection& console = FNETestHooks::addPeer(
        harness.traffic, CONSOLE_PEER_ID, network::NET_STAT_RUNNING, true);
    console.peerClass(network::PEER_CONN_CLASS_CONSOLE);

    std::vector<uint8_t> proxyRequest;
    std::vector<uint8_t> consoleResponse;
    uint8_t responseFunction = network::NET_FUNC::ILLEGAL;
    uint8_t responseSubFunction = network::NET_SUBFUNC::NOP;
    FNETestHooks::captureSubscriberOperationProxyWrite(harness.traffic, proxyRequest);
    FNETestHooks::capturePeerPayloadWrite(harness.traffic, consoleResponse,
        responseFunction, responseSubFunction);

    json::object request = json::object();
    request["operationId"].set<uint64_t>(OPERATION_ID);
    const std::string requestJson = json::value(request).serialize();
    std::vector<uint8_t> requestPayload(11U + requestJson.length(), 0U);
    ::memcpy(requestPayload.data() + 11U, requestJson.data(), requestJson.length());
    FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::SUBSCRIBER_OP, network::NET_SUBFUNC::SUBSCRIBER_OP_OPERATION,
        CONSOLE_PEER_ID, requestPayload);

    REQUIRE(proxyRequest.size() == 27U);
    CHECK(proxyRequest[11U] == 16U);
    CHECK(proxyRequest[12U] == 0U);
    CHECK(proxyRequest[13U] == 0U);
    CHECK(proxyRequest[14U] == 0U);
    const uint32_t transactionId = GET_UINT32(proxyRequest.data(), 15U)
    CHECK(transactionId != 0U);
    const uint32_t operationHigh = GET_UINT32(proxyRequest.data(), 19U)
    const uint32_t operationLow = GET_UINT32(proxyRequest.data(), 23U)
    CHECK(operationHigh == 0x00120304U);
    CHECK(operationLow == 0x05060708U);
    CHECK(consoleResponse.empty());

    std::vector<uint8_t> proxyResponse(63U, 0U);
    proxyResponse[11U] = 0U;
    SET_UINT32(transactionId, proxyResponse.data(), 15U);
    SET_UINT32(operationHigh, proxyResponse.data(), 19U);
    SET_UINT32(operationLow, proxyResponse.data(), 23U);
    proxyResponse[27U] = 1U;
    proxyResponse[28U] = static_cast<uint8_t>(network::SubscriberOperationStore::Protocol::P25);
    proxyResponse[29U] = static_cast<uint8_t>(network::SubscriberOperationStore::Kind::STATUS_QUERY);
    proxyResponse[30U] = static_cast<uint8_t>(network::SubscriberOperationStore::State::SUCCEEDED);
    SET_UINT32(TARGET_ID, proxyResponse.data(), 31U);
    SET_UINT32(RADIO_PEER_ID, proxyResponse.data(), 35U);
    SET_UINT32(0U, proxyResponse.data(), 39U);
    SET_UINT32(0x1234U, proxyResponse.data(), 43U);
    SET_UINT32(0U, proxyResponse.data(), 47U);
    SET_UINT32(1000U, proxyResponse.data(), 51U);
    SET_UINT32(0U, proxyResponse.data(), 55U);
    SET_UINT32(2000U, proxyResponse.data(), 59U);

    network::PeerNetwork upstream("127.0.0.1", 62041U, 0U, 888888U,
        "test-password", true, false, true, true, true, true, true, true,
        true, true, false, false);
    FNETestHooks::enableReplicaPeer(upstream);
    FNETestHooks::deliverSubscriberOperationProxyResponse(harness.traffic, upstream, proxyResponse);

    REQUIRE(consoleResponse.size() > FNE_COMMAND_PREFIX_LENGTH + 11U);
    CHECK(responseFunction == network::NET_FUNC::SUBSCRIBER_OP);
    CHECK(responseSubFunction == network::NET_SUBFUNC::SUBSCRIBER_OP_OPERATION);
    json::value responseValue;
    REQUIRE(json::parse(responseValue,
        std::string(reinterpret_cast<const char*>(consoleResponse.data() + FNE_COMMAND_PREFIX_LENGTH + 11U),
            consoleResponse.size() - FNE_COMMAND_PREFIX_LENGTH - 11U)).empty());
    REQUIRE(responseValue.is<json::object>());
    json::object& response = responseValue.get<json::object>();
    CHECK(response["found"].get<bool>());
    CHECK(response["operationId"].get<uint64_t>() == OPERATION_ID);
    CHECK(response["targetId"].get<uint32_t>() == TARGET_ID);
    CHECK(response["peerId"].get<uint32_t>() == RADIO_PEER_ID);
    CHECK(response["resultValue"].get<uint32_t>() == 0x1234U);
    REQUIRE(response["operations"].is<json::array>());
    CHECK(response["operations"].get<json::array>().size() == 1U);
}

TEST_CASE("FNE metadata answers packed subscriber operation proxy requests",
    "[fne][metadata][subscriber-operations][proxy]")
{
    constexpr uint32_t NEIGHBOR_PEER_ID = 3001U;
    constexpr uint32_t TRANSACTION_ID = 0x11223344U;
    constexpr uint32_t TARGET_ID = 123456U;

    FNEHarness harness;
    network::FNEPeerConnection& neighbor = FNETestHooks::addPeer(
        harness.traffic, NEIGHBOR_PEER_ID, network::NET_STAT_RUNNING, true);
    neighbor.peerClass(network::PEER_CONN_CLASS_NEIGHBOR);
    neighbor.isReplica(true);

    const uint64_t operationId = harness.traffic.subscriberOperations().oneShot(
        network::SubscriberOperationStore::Protocol::P25,
        network::SubscriberOperationStore::Kind::RADIO_CHECK, TARGET_ID, 2001U);
    REQUIRE(operationId != 0U);

    std::vector<uint8_t> responsePayload;
    uint8_t responseFunction = network::NET_FUNC::ILLEGAL;
    uint8_t responseSubFunction = network::NET_SUBFUNC::NOP;
    FNETestHooks::capturePeerPayloadWrite(harness.traffic, responsePayload,
        responseFunction, responseSubFunction);

    std::vector<uint8_t> requestPayload(27U, 0U);
    requestPayload[11U] = 4U;
    SET_UINT32(TRANSACTION_ID, requestPayload.data(), 15U);
    SET_UINT32(static_cast<uint32_t>(operationId >> 32U), requestPayload.data(), 19U);
    SET_UINT32(static_cast<uint32_t>(operationId & 0xFFFFFFFFU), requestPayload.data(), 23U);
    FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::SUBSCRIBER_OP,
        network::NET_SUBFUNC::SUBSCRIBER_OP_PROXY_REQUEST,
        NEIGHBOR_PEER_ID, requestPayload);

    REQUIRE(responsePayload.size() == 63U);
    CHECK(responseFunction == network::NET_FUNC::SUBSCRIBER_OP);
    CHECK(responseSubFunction == network::NET_SUBFUNC::SUBSCRIBER_OP_PROXY_RESPONSE);
    CHECK(responsePayload[11U] == 0U);
    CHECK(responsePayload[27U] == 1U);
    const uint32_t responseTransactionId = GET_UINT32(responsePayload.data(), 15U)
    const uint32_t responseTargetId = GET_UINT32(responsePayload.data(), 31U)
    CHECK(responseTransactionId == TRANSACTION_ID);
    CHECK(responseTargetId == TARGET_ID);

    responsePayload.clear();
    requestPayload.pop_back();
    FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::SUBSCRIBER_OP,
        network::NET_SUBFUNC::SUBSCRIBER_OP_PROXY_REQUEST,
        NEIGHBOR_PEER_ID, requestPayload);
    CHECK(responsePayload.empty());
}

TEST_CASE("FNE metadata starts subscriber operations before transmission",
    "[fne][metadata][subscriber-operations]")
{
    constexpr uint32_t CONSOLE_PEER_ID = 1001U;
    constexpr uint32_t RADIO_PEER_ID = 2001U;
    constexpr uint32_t SUBSCRIBER_ID = 123456U;
    const uint8_t dmrSlot = 1U;

    FNEHarness harness;
    network::FNEPeerConnection& console = FNETestHooks::addPeer(
        harness.traffic, CONSOLE_PEER_ID, network::NET_STAT_RUNNING, true);
    console.peerClass(network::PEER_CONN_CLASS_CONSOLE);
    FNETestHooks::addPeer(harness.traffic, RADIO_PEER_ID, network::NET_STAT_RUNNING, true);

    std::vector<uint8_t> responsePayload;
    uint8_t responseFunction = network::NET_FUNC::ILLEGAL;
    uint8_t responseSubFunction = network::NET_SUBFUNC::NOP;
    std::vector<uint32_t> peerWrites;
    FNETestHooks::capturePeerPayloadWrite(harness.traffic, responsePayload,
        responseFunction, responseSubFunction, &peerWrites);

    json::object request = json::object();
    request["protocol"].set<std::string>("p25");
    request["operation"].set<std::string>("radio-check");
    request["targetId"].set<uint32_t>(SUBSCRIBER_ID);
    request["peerId"].set<uint32_t>(RADIO_PEER_ID);
    const std::string requestJson = json::value(request).serialize();
    std::vector<uint8_t> requestPayload(11U + requestJson.length(), 0U);
    ::memcpy(requestPayload.data() + 11U, requestJson.data(), requestJson.length());

    FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::SUBSCRIBER_OP, network::NET_SUBFUNC::SUBSCRIBER_OP_START,
        CONSOLE_PEER_ID, requestPayload);

    REQUIRE(responsePayload.size() > FNE_COMMAND_PREFIX_LENGTH + 11U);
    CHECK(responseFunction == network::NET_FUNC::SUBSCRIBER_OP);
    CHECK(responseSubFunction == network::NET_SUBFUNC::SUBSCRIBER_OP_START);
    REQUIRE(peerWrites.size() == 2U);
    CHECK(peerWrites.front() == RADIO_PEER_ID);
    CHECK(peerWrites.back() == CONSOLE_PEER_ID);

    json::value responseValue;
    REQUIRE(json::parse(responseValue,
        std::string(reinterpret_cast<const char*>(responsePayload.data() + FNE_COMMAND_PREFIX_LENGTH + 11U),
            responsePayload.size() - FNE_COMMAND_PREFIX_LENGTH - 11U))
                .empty());
    REQUIRE(responseValue.is<json::object>());
    json::object& response = responseValue.get<json::object>();
    CHECK(response["found"].get<bool>());
    CHECK(response["state"].get<std::string>() == "pending");
    CHECK(response["targetId"].get<uint32_t>() == SUBSCRIBER_ID);
    CHECK(response["peerId"].get<uint32_t>() == RADIO_PEER_ID);

    const uint64_t operationId = response["operationId"].get<uint64_t>();
    network::SubscriberOperationStore::Operation operation;
    REQUIRE(harness.traffic.subscriberOperations().get(operationId, operation));
    CHECK(operation.kind == network::SubscriberOperationStore::Kind::RADIO_CHECK);
    CHECK(operation.state == network::SubscriberOperationStore::State::PENDING);

    request["protocol"].set<std::string>("dmr");
    request["slot"].set<uint8_t>(dmrSlot);
    const std::string dmrRequestJson = json::value(request).serialize();
    requestPayload.assign(11U + dmrRequestJson.length(), 0U);
    ::memcpy(requestPayload.data() + 11U, dmrRequestJson.data(), dmrRequestJson.length());
    responsePayload.clear();
    peerWrites.clear();

    FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::SUBSCRIBER_OP, network::NET_SUBFUNC::SUBSCRIBER_OP_START,
        CONSOLE_PEER_ID, requestPayload);

    REQUIRE(responsePayload.size() > FNE_COMMAND_PREFIX_LENGTH + 11U);
    REQUIRE(peerWrites.size() == 2U);
    CHECK(peerWrites.front() == RADIO_PEER_ID);
    CHECK(peerWrites.back() == CONSOLE_PEER_ID);
    REQUIRE(json::parse(responseValue,
        std::string(reinterpret_cast<const char*>(responsePayload.data() + FNE_COMMAND_PREFIX_LENGTH + 11U),
            responsePayload.size() - FNE_COMMAND_PREFIX_LENGTH - 11U))
                .empty());
    REQUIRE(responseValue.is<json::object>());
    json::object& dmrResponse = responseValue.get<json::object>();
    CHECK(dmrResponse["found"].get<bool>());
    const uint64_t dmrOperationId = dmrResponse["operationId"].get<uint64_t>();
    REQUIRE(harness.traffic.subscriberOperations().get(dmrOperationId, operation));
    CHECK(operation.protocol == network::SubscriberOperationStore::Protocol::DMR);
    CHECK(operation.kind == network::SubscriberOperationStore::Kind::RADIO_CHECK);
    CHECK(operation.state == network::SubscriberOperationStore::State::PENDING);
}

TEST_CASE("FNE records radio-check responses and permits selective relay",
    "[fne][subscriber-operations][routing]")
{
    constexpr uint32_t SOURCE_PEER_ID = 1001U;
    constexpr uint32_t OTHER_PEER_ID = 1002U;
    constexpr uint32_t SUBSCRIBER_ID = 123456U;

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        FNEHarness harness;
        FNETestHooks::addPeer(harness.traffic, SOURCE_PEER_ID, network::NET_STAT_RUNNING, true);
        FNETestHooks::addPeer(harness.traffic, OTHER_PEER_ID, network::NET_STAT_RUNNING, true);

        const network::SubscriberOperationStore::Protocol storeProtocol =
            protocol == FNETestHooks::ParrotProtocol::DMR ? network::SubscriberOperationStore::Protocol::DMR : network::SubscriberOperationStore::Protocol::P25;
        const uint64_t operationId = harness.traffic.subscriberOperations().start(storeProtocol,
            network::SubscriberOperationStore::Kind::RADIO_CHECK, SUBSCRIBER_ID, SOURCE_PEER_ID);
        REQUIRE(operationId != 0U);

        CHECK(FNETestHooks::processRadioCheckResponse(
            harness.traffic, protocol, SOURCE_PEER_ID, SUBSCRIBER_ID));

        network::SubscriberOperationStore::Operation operation;
        REQUIRE(harness.traffic.subscriberOperations().get(operationId, operation));
        CHECK(operation.state == network::SubscriberOperationStore::State::SUCCEEDED);
        CHECK(operation.peerId == SOURCE_PEER_ID);
    }
}

TEST_CASE("FNE unit route registry timestamps learned routes", "[fne][routing][u2u][registry]")
{
    network::UnitRouteRegistry registry(1000U);

    REQUIRE(registry.update(2001U, 1001U, 1001U, true, 100U));
    CHECK(registry.resolve(2001U, 1099U).valid);
    CHECK_FALSE(registry.resolve(2001U, 1100U).valid);

    const std::vector<network::UnitRoute> expired = registry.expire(1100U);
    REQUIRE(expired.size() == 1U);
    CHECK(expired[0U].unitId == 2001U);
    CHECK_FALSE(registry.resolve(2001U, 1100U).valid);
}

TEST_CASE("FNE explicit unit registrations do not expire", "[fne][routing][u2u][registry]")
{
    network::UnitRouteRegistry registry(1000U);

    REQUIRE(registry.update(2001U, 1001U, 1001U, false, 100U));
    CHECK(registry.expire(100000U).empty());
    const network::UnitRoute route = registry.resolve(2001U, 100000U);
    REQUIRE(route.valid);
    CHECK(route.peerId == 1001U);
    CHECK_FALSE(route.learned);
}

TEST_CASE("FNE unit route registry validates, refreshes, and moves learned routes",
    "[fne][routing][u2u][registry]")
{
    network::UnitRouteRegistry registry(1000U);

    CHECK_FALSE(registry.update(0U, 1001U, 1001U, true, 100U));
    CHECK_FALSE(registry.update(2001U, 0U, 1001U, true, 100U));
    REQUIRE(registry.update(2001U, 1001U, 0U, true, 100U));
    CHECK(registry.resolve(2001U, 100U).ssrc == 1001U);

    REQUIRE(registry.update(2001U, 1001U, 3001U, true, 900U));
    CHECK(registry.resolve(2001U, 1899U).valid);
    CHECK_FALSE(registry.resolve(2001U, 1900U).valid);

    REQUIRE(registry.update(2001U, 1002U, 3002U, true, 2000U));
    const network::UnitRoute moved = registry.resolve(2001U, 2000U);
    REQUIRE(moved.valid);
    CHECK(moved.peerId == 1002U);
    CHECK(moved.ssrc == 3002U);
}

TEST_CASE("FNE explicit unit routes resist traffic learning and support removal",
    "[fne][routing][u2u][registry]")
{
    network::UnitRouteRegistry registry(1000U);

    REQUIRE(registry.update(2001U, 1001U, 3001U, false, 100U));
    CHECK_FALSE(registry.update(2001U, 1002U, 3002U, true, 200U));
    REQUIRE(registry.update(2001U, 1001U, 3003U, true, 300U));

    const network::UnitRoute route = registry.resolve(2001U, 5000U);
    REQUIRE(route.valid);
    CHECK(route.peerId == 1001U);
    CHECK(route.ssrc == 3001U);
    CHECK_FALSE(route.learned);
    CHECK_FALSE(registry.erase(2001U, 1002U));
    CHECK(registry.erase(2001U, 1001U));
    CHECK_FALSE(registry.resolve(2001U, 5000U).valid);
}

TEST_CASE("FNE unit route snapshots replace only the selected peer",
    "[fne][routing][u2u][registry]")
{
    network::UnitRouteRegistry registry(1000U);
    REQUIRE(registry.update(2001U, 1001U, 1001U, false, 100U));
    REQUIRE(registry.update(2002U, 1001U, 1001U, false, 100U));
    REQUIRE(registry.update(2003U, 1002U, 1002U, false, 100U));

    registry.replacePeer(1001U, std::vector<uint32_t>{ 2002U, 2004U, 0U }, 3001U, 200U);
    CHECK_FALSE(registry.resolve(2001U, 200U).valid);
    CHECK(registry.resolve(2002U, 200U).peerId == 1001U);
    CHECK(registry.resolve(2003U, 200U).peerId == 1002U);
    CHECK(registry.resolve(2004U, 200U).ssrc == 3001U);

    std::vector<uint32_t> removed = registry.erasePeer(1001U);
    std::sort(removed.begin(), removed.end());
    CHECK(removed == std::vector<uint32_t>{ 2002U, 2004U });
    CHECK(registry.resolve(2003U, 200U).valid);
}

TEST_CASE("FNE orders each digital protocol stream without blocking independent calls", "[fne][ordering]")
{
    FNEHarness harness;
    FNETestHooks::startTrafficWorkerPool(harness.traffic);

    const std::vector<FNETestHooks::ParrotProtocol> protocols{
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN
    };

    for (const FNETestHooks::ParrotProtocol protocol : protocols) {
        std::mutex mutex;
        std::condition_variable condition;
        bool firstStarted = false;
        bool releaseFirst = false;
        bool secondStartedEarly = false;
        bool independentCompleted = false;
        uint32_t completed = 0U;
        std::vector<uint32_t> streamOrder;

        FNETestHooks::setOrderedFrameHandler(harness.traffic, protocol,
            [&](const uint8_t*, uint32_t, uint32_t peerId, uint32_t, uint16_t,
                uint32_t streamId, bool) {
                std::unique_lock<std::mutex> lock(mutex);
                if (peerId == 1002U && streamId == 3002U) {
                    independentCompleted = true;
                    completed++;
                    condition.notify_all();
                    return;
                }

                if (streamOrder.empty()) {
                    firstStarted = true;
                    condition.notify_all();
                    condition.wait(lock, [&]() { return releaseFirst; });
                    streamOrder.push_back(1U);
                }
                else {
                    secondStartedEarly = !releaseFirst;
                    streamOrder.push_back(2U);
                }
                completed++;
                condition.notify_all();
            });

        const auto enqueueTime = std::chrono::steady_clock::now();
        const bool firstQueued = FNETestHooks::enqueueOrderedFrame(harness.traffic, protocol,
            1001U, 2001U, 3001U);

        bool firstRanPromptly = false;
        {
            std::unique_lock<std::mutex> lock(mutex);
            firstRanPromptly = condition.wait_for(lock, std::chrono::milliseconds(250),
                [&]() { return firstStarted; });
        }
        const auto firstDispatchDelay = std::chrono::steady_clock::now() - enqueueTime;

        const bool secondQueued = FNETestHooks::enqueueOrderedFrame(harness.traffic, protocol,
            1001U, 2001U, 3001U);
        const bool independentQueued = FNETestHooks::enqueueOrderedFrame(harness.traffic, protocol,
            1002U, 2002U, 3002U);

        bool independentRanWhileBlocked = false;
        {
            std::unique_lock<std::mutex> lock(mutex);
            independentRanWhileBlocked = condition.wait_for(lock, std::chrono::seconds(2),
                [&]() { return independentCompleted; });
            releaseFirst = true;
            condition.notify_all();
            condition.wait_for(lock, std::chrono::seconds(2), [&]() { return completed == 3U; });
        }

        FNETestHooks::clearOrderedFrameHandler(harness.traffic, protocol);

        CHECK(firstQueued);
        CHECK(secondQueued);
        CHECK(independentQueued);
        CHECK(firstRanPromptly);
        CHECK(firstDispatchDelay < std::chrono::milliseconds(250));
        CHECK(independentRanWhileBlocked);
        CHECK_FALSE(secondStartedEarly);
        CHECK(completed == 3U);
        CHECK(streamOrder == std::vector<uint32_t>{ 1U, 2U });
    }

    FNETestHooks::stopTrafficWorkerPool(harness.traffic);
}

TEST_CASE("FNE ordered protocol queues preserve burst FIFO and allow stream reuse", "[fne][ordering][fifo]")
{
    constexpr uint16_t BURST_LENGTH = 32U;
    FNEHarness harness;
    FNETestHooks::startTrafficWorkerPool(harness.traffic);

    const std::vector<FNETestHooks::ParrotProtocol> protocols{
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN
    };

    for (const FNETestHooks::ParrotProtocol protocol : protocols) {
        std::mutex mutex;
        std::condition_variable condition;
        std::vector<uint16_t> sequences;

        FNETestHooks::setOrderedFrameHandler(harness.traffic, protocol,
            [&](const uint8_t*, uint32_t, uint32_t, uint32_t, uint16_t pktSeq,
                uint32_t, bool) {
                std::lock_guard<std::mutex> lock(mutex);
                sequences.push_back(pktSeq);
                condition.notify_all();
            });

        for (uint16_t sequence = 1U; sequence <= BURST_LENGTH; sequence++) {
            REQUIRE(FNETestHooks::enqueueOrderedFrame(harness.traffic, protocol,
                1101U, 2101U, 3101U, sequence));
        }

        bool burstCompleted = false;
        {
            std::unique_lock<std::mutex> lock(mutex);
            burstCompleted = condition.wait_for(lock, std::chrono::seconds(2),
                [&]() { return sequences.size() == BURST_LENGTH; });
        }

        REQUIRE(burstCompleted);
        std::vector<uint16_t> expected;
        for (uint16_t sequence = 1U; sequence <= BURST_LENGTH; sequence++)
            expected.push_back(sequence);
        CHECK(sequences == expected);

        // The first burst drains and removes the stream state. Reusing the exact
        // key must schedule a fresh task instead of leaving the stream stranded.
        REQUIRE(FNETestHooks::enqueueOrderedFrame(harness.traffic, protocol,
            1101U, 2101U, 3101U, BURST_LENGTH + 1U));

        bool reusedStreamCompleted = false;
        {
            std::unique_lock<std::mutex> lock(mutex);
            reusedStreamCompleted = condition.wait_for(lock, std::chrono::milliseconds(250),
                [&]() { return sequences.size() == BURST_LENGTH + 1U; });
        }

        CHECK(reusedStreamCompleted);
        REQUIRE(sequences.size() == BURST_LENGTH + 1U);
        CHECK(sequences.back() == BURST_LENGTH + 1U);
        FNETestHooks::clearOrderedFrameHandler(harness.traffic, protocol);
    }

    FNETestHooks::stopTrafficWorkerPool(harness.traffic);
}

TEST_CASE("FNE ordered protocol queues do not wait for or normalize packet sequences", "[fne][ordering][late-entry]")
{
    FNEHarness harness;
    FNETestHooks::startTrafficWorkerPool(harness.traffic);

    const std::vector<FNETestHooks::ParrotProtocol> protocols{
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN
    };
    const std::vector<uint16_t> arrivals{ 25U, 23U, 23U, 24U };

    for (const FNETestHooks::ParrotProtocol protocol : protocols) {
        std::mutex mutex;
        std::condition_variable condition;
        std::vector<uint16_t> delivered;

        FNETestHooks::setOrderedFrameHandler(harness.traffic, protocol,
            [&](const uint8_t*, uint32_t, uint32_t, uint32_t, uint16_t pktSeq,
                uint32_t, bool) {
                std::lock_guard<std::mutex> lock(mutex);
                delivered.push_back(pktSeq);
                condition.notify_all();
            });

        for (const uint16_t sequence : arrivals) {
            REQUIRE(FNETestHooks::enqueueOrderedFrame(harness.traffic, protocol,
                1151U, 2151U, 3151U, sequence));
        }

        bool allDelivered = false;
        {
            std::unique_lock<std::mutex> lock(mutex);
            allDelivered = condition.wait_for(lock, std::chrono::milliseconds(250),
                [&]() { return delivered.size() == arrivals.size(); });
        }

        CHECK(allDelivered);
        CHECK(delivered == arrivals);
        FNETestHooks::clearOrderedFrameHandler(harness.traffic, protocol);
    }

    FNETestHooks::stopTrafficWorkerPool(harness.traffic);
}

TEST_CASE("FNE ordered protocol keys isolate every traffic origin dimension", "[fne][ordering][keys]")
{
    FNEHarness harness;
    FNETestHooks::startTrafficWorkerPool(harness.traffic);

    const std::vector<FNETestHooks::ParrotProtocol> protocols{
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN
    };

    for (const FNETestHooks::ParrotProtocol protocol : protocols) {
        std::mutex mutex;
        std::condition_variable condition;
        bool blockedFrameStarted = false;
        bool releaseBlockedFrame = false;
        uint32_t independentCompleted = 0U;
        uint32_t totalCompleted = 0U;

        FNETestHooks::setOrderedFrameHandler(harness.traffic, protocol,
            [&](const uint8_t*, uint32_t, uint32_t, uint32_t, uint16_t pktSeq,
                uint32_t, bool) {
                std::unique_lock<std::mutex> lock(mutex);
                if (pktSeq == 1U) {
                    blockedFrameStarted = true;
                    condition.notify_all();
                    condition.wait(lock, [&]() { return releaseBlockedFrame; });
                }
                else {
                    independentCompleted++;
                }
                totalCompleted++;
                condition.notify_all();
            });

        const bool blockedQueued = FNETestHooks::enqueueOrderedFrame(harness.traffic, protocol,
            1201U, 2201U, 3201U, 1U, false);
        bool blockedRanPromptly = false;
        {
            std::unique_lock<std::mutex> lock(mutex);
            blockedRanPromptly = condition.wait_for(lock, std::chrono::milliseconds(250),
                [&]() { return blockedFrameStarted; });
        }

        // Each frame differs from the blocked key in exactly one field.
        const bool peerVariantQueued = FNETestHooks::enqueueOrderedFrame(harness.traffic, protocol,
            1202U, 2201U, 3201U, 2U, false);
        const bool ssrcVariantQueued = FNETestHooks::enqueueOrderedFrame(harness.traffic, protocol,
            1201U, 2202U, 3201U, 3U, false);
        const bool streamVariantQueued = FNETestHooks::enqueueOrderedFrame(harness.traffic, protocol,
            1201U, 2201U, 3202U, 4U, false);
        const bool directionVariantQueued = FNETestHooks::enqueueOrderedFrame(harness.traffic, protocol,
            1201U, 2201U, 3201U, 5U, true);

        bool keysRanIndependently = false;
        {
            std::unique_lock<std::mutex> lock(mutex);
            keysRanIndependently = condition.wait_for(lock, std::chrono::seconds(2),
                [&]() { return independentCompleted == 4U; });
            releaseBlockedFrame = true;
            condition.notify_all();
            condition.wait_for(lock, std::chrono::seconds(2),
                [&]() { return totalCompleted == 5U; });
        }

        CHECK(blockedQueued);
        CHECK(blockedRanPromptly);
        CHECK(peerVariantQueued);
        CHECK(ssrcVariantQueued);
        CHECK(streamVariantQueued);
        CHECK(directionVariantQueued);
        CHECK(keysRanIndependently);
        CHECK(totalCompleted == 5U);
        FNETestHooks::clearOrderedFrameHandler(harness.traffic, protocol);
    }

    FNETestHooks::stopTrafficWorkerPool(harness.traffic);
}

TEST_CASE("FNE protocol dispatch validates peers before ordered delivery", "[fne][ordering][dispatch]")
{
    constexpr uint32_t AUTHORIZED_PEER = 1301U;
    constexpr uint32_t UNAUTHORIZED_PEER = 1302U;
    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, AUTHORIZED_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::startTrafficWorkerPool(harness.traffic);

    struct ProtocolCase {
        FNETestHooks::ParrotProtocol protocol;
        network::NET_SUBFUNC::ENUM subFunction;
    };
    const std::vector<ProtocolCase> protocols{
        { FNETestHooks::ParrotProtocol::DMR, network::NET_SUBFUNC::PROTOCOL_SUBFUNC_DMR },
        { FNETestHooks::ParrotProtocol::P25, network::NET_SUBFUNC::PROTOCOL_SUBFUNC_P25 },
        { FNETestHooks::ParrotProtocol::P25P2, network::NET_SUBFUNC::PROTOCOL_SUBFUNC_P25_P2 },
        { FNETestHooks::ParrotProtocol::NXDN, network::NET_SUBFUNC::PROTOCOL_SUBFUNC_NXDN }
    };

    for (const ProtocolCase& protocolCase : protocols) {
        std::mutex mutex;
        std::condition_variable condition;
        uint32_t deliveries = 0U;
        uint32_t deliveredPeerId = 0U;

        FNETestHooks::setOrderedFrameHandler(harness.traffic, protocolCase.protocol,
            [&](const uint8_t*, uint32_t, uint32_t peerId, uint32_t, uint16_t,
                uint32_t, bool) {
                std::lock_guard<std::mutex> lock(mutex);
                deliveries++;
                deliveredPeerId = peerId;
                condition.notify_all();
            });

        const std::vector<uint8_t> packet{ 0U };
        FNETestHooks::dispatchTraffic(harness.traffic, network::NET_FUNC::PROTOCOL,
            protocolCase.subFunction, UNAUTHORIZED_PEER, packet);

        {
            std::unique_lock<std::mutex> lock(mutex);
            CHECK_FALSE(condition.wait_for(lock, std::chrono::milliseconds(50),
                [&]() { return deliveries != 0U; }));
        }

        FNETestHooks::dispatchTraffic(harness.traffic, network::NET_FUNC::PROTOCOL,
            protocolCase.subFunction, AUTHORIZED_PEER, packet);

        bool authorizedDelivered = false;
        {
            std::unique_lock<std::mutex> lock(mutex);
            authorizedDelivered = condition.wait_for(lock, std::chrono::milliseconds(250),
                [&]() { return deliveries == 1U; });
        }

        CHECK(authorizedDelivered);
        CHECK(deliveries == 1U);
        CHECK(deliveredPeerId == AUTHORIZED_PEER);
        FNETestHooks::clearOrderedFrameHandler(harness.traffic, protocolCase.protocol);
    }

    FNETestHooks::stopTrafficWorkerPool(harness.traffic);
}

TEST_CASE("FNE parrot playback honors affiliated-required talkgroups", "[fne][parrot][affiliations]")
{
    constexpr uint32_t PARROT_TG = 3100U;
    constexpr uint32_t OTHER_TG = 3200U;
    constexpr uint32_t AFFILIATED_PEER = 1001U;
    constexpr uint32_t UNAFFILIATED_PEER = 1002U;
    constexpr uint32_t OTHER_TG_PEER = 1003U;

    FNEHarness harness;
    harness.talkgroups.addEntry(PARROT_TG, 0U, true, true);

    FNETestHooks::addPeer(harness.traffic, AFFILIATED_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, UNAFFILIATED_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, OTHER_TG_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::addGroupAffiliation(harness.traffic, AFFILIATED_PEER, 2001U, PARROT_TG);
    FNETestHooks::addGroupAffiliation(harness.traffic, OTHER_TG_PEER, 2003U, OTHER_TG);

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN,
        FNETestHooks::ParrotProtocol::ANALOG
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        std::vector<uint32_t> destinations;
        FNETestHooks::capturePeerWrites(harness.traffic, destinations);

        FNETestHooks::playbackParrotFrame(harness.traffic, protocol,
            UNAFFILIATED_PEER, 2002U, PARROT_TG);

        REQUIRE(destinations == std::vector<uint32_t>{ AFFILIATED_PEER });
    }
}

TEST_CASE("FNE call handlers enforce group peer-routing precedence", "[fne][callhandler][routing]")
{
    constexpr uint32_t TALK_GROUP = 3100U;
    constexpr uint32_t INCLUDED_PEER = 1001U;
    constexpr uint32_t OTHER_PEER = 1002U;
    constexpr uint32_t REPLICA_PEER = 1003U;
    constexpr uint32_t SYSVIEW_PEER = 1004U;

    FNEHarness harness;
    harness.talkgroups.addEntry(TALK_GROUP, 1U, true, true);
    lookups::TalkgroupRuleGroupVoice talkgroup = harness.talkgroups.find(TALK_GROUP, 1U);
    lookups::TalkgroupRuleConfig config = talkgroup.config();
    config.inclusion({ INCLUDED_PEER });
    config.exclusion({ INCLUDED_PEER });
    talkgroup.config(config);
    harness.talkgroups.addEntry(talkgroup);

    FNETestHooks::addPeer(harness.traffic, INCLUDED_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::addGroupAffiliation(harness.traffic, INCLUDED_PEER, 2001U, TALK_GROUP);
    FNETestHooks::addPeer(harness.traffic, OTHER_PEER, network::NET_STAT_RUNNING, true);
    network::FNEPeerConnection& replica = FNETestHooks::addPeer(
        harness.traffic, REPLICA_PEER, network::NET_STAT_RUNNING, true);
    replica.isReplica(true);
    network::FNEPeerConnection& sysview = FNETestHooks::addPeer(
        harness.traffic, SYSVIEW_PEER, network::NET_STAT_RUNNING, true);
    sysview.peerClass(network::PEER_CONN_CLASS_SYSVIEW);

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN,
        FNETestHooks::ParrotProtocol::ANALOG
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        CHECK(FNETestHooks::isPeerPermitted(
            harness.traffic, protocol, INCLUDED_PEER, TALK_GROUP));
        CHECK_FALSE(FNETestHooks::isPeerPermitted(
            harness.traffic, protocol, OTHER_PEER, TALK_GROUP));
        CHECK(FNETestHooks::isPeerPermitted(
            harness.traffic, protocol, REPLICA_PEER, TALK_GROUP));
        CHECK(FNETestHooks::isPeerPermitted(
            harness.traffic, protocol, SYSVIEW_PEER, TALK_GROUP));
    }
}

TEST_CASE("FNE call handlers apply affiliation routing exceptions", "[fne][callhandler][routing]")
{
    constexpr uint32_t TALK_GROUP = 3100U;
    constexpr uint32_t NORMAL_PEER = 1001U;
    constexpr uint32_t CONSOLE_PEER = 1002U;
    constexpr uint32_t CONVENTIONAL_PEER = 1003U;
    constexpr uint32_t VOICE_CHANNEL_PEER = 1004U;
    constexpr uint32_t CONTROL_CHANNEL_PEER = 2004U;

    FNEHarness harness;
    harness.talkgroups.addEntry(TALK_GROUP, 1U, true, true);
    FNETestHooks::addPeer(harness.traffic, NORMAL_PEER, network::NET_STAT_RUNNING, true);
    network::FNEPeerConnection& console = FNETestHooks::addPeer(
        harness.traffic, CONSOLE_PEER, network::NET_STAT_RUNNING, true);
    console.peerClass(network::PEER_CONN_CLASS_CONSOLE);
    network::FNEPeerConnection& conventional = FNETestHooks::addPeer(
        harness.traffic, CONVENTIONAL_PEER, network::NET_STAT_RUNNING, true);
    conventional.peerClass(network::PEER_CONN_CLASS_STANDARD);
    conventional.isConventional(true);
    network::FNEPeerConnection& voiceChannel = FNETestHooks::addPeer(
        harness.traffic, VOICE_CHANNEL_PEER, network::NET_STAT_RUNNING, true);
    voiceChannel.ccPeerId(CONTROL_CHANNEL_PEER);
    FNETestHooks::addGroupAffiliation(
        harness.traffic, CONTROL_CHANNEL_PEER, 2001U, TALK_GROUP);
    FNETestHooks::allowConventionalAffiliationOverride(harness.traffic, true);

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN,
        FNETestHooks::ParrotProtocol::ANALOG
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        CHECK_FALSE(FNETestHooks::isPeerPermitted(
            harness.traffic, protocol, NORMAL_PEER, TALK_GROUP));
        CHECK(FNETestHooks::isPeerPermitted(
            harness.traffic, protocol, NORMAL_PEER, TALK_GROUP, true, true));
        CHECK(FNETestHooks::isPeerPermitted(
            harness.traffic, protocol, CONSOLE_PEER, TALK_GROUP));
        CHECK(FNETestHooks::isPeerPermitted(
            harness.traffic, protocol, CONVENTIONAL_PEER, TALK_GROUP));
        CHECK(FNETestHooks::isPeerPermitted(
            harness.traffic, protocol, VOICE_CHANNEL_PEER, TALK_GROUP));
    }
}

TEST_CASE("FNE call handlers reject globally disabled unit-to-unit traffic", "[fne][callhandler][routing][u2u]")
{
    constexpr uint32_t PEER_ID = 1001U;
    constexpr uint32_t DESTINATION_ID = 2001U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, PEER_ID, network::NET_STAT_RUNNING, true);
    FNETestHooks::disallowU2U(harness.traffic, true);

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN,
        FNETestHooks::ParrotProtocol::ANALOG
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        CHECK_FALSE(FNETestHooks::isPeerPermitted(
            harness.traffic, protocol, PEER_ID, DESTINATION_ID, false));
    }
}

TEST_CASE("FNE call handlers enforce per-peer unit-to-unit authorization", "[fne][callhandler][routing][u2u]")
{
    constexpr uint32_t SOURCE_PEER = 1001U;
    constexpr uint32_t TARGET_PEER = 1002U;
    constexpr uint32_t DESTINATION_ID = 2001U;

    FNEHarness harness;
    lookups::PeerListLookup peers("", 0U, true, false);
    lookups::PeerId sourceEntry(SOURCE_PEER, "source", "", false);
    sourceEntry.allowUnitToUnit(false);
    peers.addEntry(SOURCE_PEER, sourceEntry);
    harness.traffic.setLookups(&harness.radios, nullptr, &harness.talkgroups, &peers, nullptr, nullptr);

    FNETestHooks::addPeer(harness.traffic, SOURCE_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, TARGET_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::registerP25Unit(harness.traffic, TARGET_PEER, DESTINATION_ID);

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        CHECK_FALSE(FNETestHooks::isPeerPermitted(
            harness.traffic, protocol, SOURCE_PEER, DESTINATION_ID, false));
    }
}

TEST_CASE("FNE private-call unknown destinations reject or flood by policy",
    "[fne][routing][u2u][policy]")
{
    FNEHarness harness;

    FNETestHooks::configurePrivateCallRouting(harness.traffic, true, "reject", true, 300000U);
    CHECK_FALSE(FNETestHooks::isUnitRouteAvailable(harness.traffic, 2001U));
    CHECK_FALSE(FNETestHooks::isUnitRouteAvailable(harness.traffic, 0U));

    FNETestHooks::configurePrivateCallRouting(harness.traffic, true, "flood", true, 300000U);
    CHECK(FNETestHooks::isUnitRouteAvailable(harness.traffic, 2001U));
    CHECK_FALSE(FNETestHooks::isUnitRouteAvailable(harness.traffic, 0U));

    FNETestHooks::configurePrivateCallRouting(harness.traffic, false, "flood", true, 300000U);
    CHECK_FALSE(FNETestHooks::isUnitRouteAvailable(harness.traffic, 2001U));
}

TEST_CASE("FNE private-call traffic learning honors policy and peer authorization",
    "[fne][routing][u2u][learning]")
{
    constexpr uint32_t ALLOWED_PEER = 1001U;
    constexpr uint32_t DENIED_PEER = 1002U;
    constexpr uint32_t UNIT_ID = 2001U;

    FNEHarness harness;
    lookups::PeerListLookup peers("", 0U, true, false);
    lookups::PeerId allowed(ALLOWED_PEER, "allowed", "", false);
    allowed.allowUnitToUnit(true);
    peers.addEntry(ALLOWED_PEER, allowed);
    lookups::PeerId denied(DENIED_PEER, "denied", "", false);
    denied.allowUnitToUnit(false);
    peers.addEntry(DENIED_PEER, denied);
    harness.traffic.setLookups(&harness.radios, nullptr, &harness.talkgroups, &peers, nullptr, nullptr);
    FNETestHooks::registerP25Unit(harness.traffic, ALLOWED_PEER, 2999U);
    FNETestHooks::registerP25Unit(harness.traffic, DENIED_PEER, 2998U);

    FNETestHooks::configurePrivateCallRouting(harness.traffic, true, "reject", false, 300000U);
    FNETestHooks::learnUnitRoute(harness.traffic, ALLOWED_PEER, UNIT_ID, 3001U);
    CHECK(FNETestHooks::findUnitRoute(harness.traffic, UNIT_ID) == 0U);

    FNETestHooks::configurePrivateCallRouting(harness.traffic, true, "reject", true, 300000U);
    FNETestHooks::learnUnitRoute(harness.traffic, DENIED_PEER, UNIT_ID, 3002U);
    CHECK(FNETestHooks::findUnitRoute(harness.traffic, UNIT_ID) == 0U);

    FNETestHooks::learnUnitRoute(harness.traffic, ALLOWED_PEER, UNIT_ID, 3001U);
    CHECK(FNETestHooks::findUnitRoute(harness.traffic, UNIT_ID) == ALLOWED_PEER);
    CHECK(FNETestHooks::isUnitRouteAvailable(harness.traffic, UNIT_ID));
}

TEST_CASE("FNE private-call registration snapshots and peer teardown clean routes",
    "[fne][routing][u2u][lifecycle]")
{
    constexpr uint32_t PEER_ID = 1001U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, PEER_ID, network::NET_STAT_RUNNING, true);
    FNETestHooks::registerP25Unit(harness.traffic, PEER_ID, 2001U);
    REQUIRE(FNETestHooks::replaceUnitRegistrations(
        harness.traffic, PEER_ID, std::vector<uint32_t>{ 2002U, 2003U }, 3001U));
    CHECK(FNETestHooks::findUnitRoute(harness.traffic, 2001U) == 0U);
    CHECK(FNETestHooks::findUnitRoute(harness.traffic, 2002U) == PEER_ID);
    CHECK(FNETestHooks::findUnitRoute(harness.traffic, 2003U) == PEER_ID);

    FNETestHooks::teardownPeer(harness.traffic, PEER_ID);
    CHECK(FNETestHooks::findUnitRoute(harness.traffic, 2002U) == 0U);
    CHECK(FNETestHooks::findUnitRoute(harness.traffic, 2003U) == 0U);
}

TEST_CASE("FNE private-call grants target only the registered next hop",
    "[fne][callhandler][routing][u2u][grants]")
{
    constexpr uint32_t SOURCE_PEER = 1001U;
    constexpr uint32_t TARGET_PEER = 1002U;
    constexpr uint32_t OTHER_PEER = 1003U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t DESTINATION_ID = 2002U;

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::NXDN
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        FNEHarness harness;
        FNETestHooks::addPeer(harness.traffic, SOURCE_PEER, network::NET_STAT_RUNNING, true);
        FNETestHooks::addPeer(harness.traffic, TARGET_PEER, network::NET_STAT_RUNNING, true);
        FNETestHooks::addPeer(harness.traffic, OTHER_PEER, network::NET_STAT_RUNNING, true);
        harness.radios.addEntry(SOURCE_ID, true, "test source");
        harness.radios.addEntry(DESTINATION_ID, true, "test destination");
        FNETestHooks::registerP25Unit(harness.traffic, TARGET_PEER, DESTINATION_ID);

        std::vector<uint32_t> writes;
        FNETestHooks::capturePeerWrites(harness.traffic, writes);
        bool accepted = false;
        if (protocol == FNETestHooks::ParrotProtocol::DMR) {
            accepted = FNETestHooks::processDMRGrantRequest(
                harness.traffic, SOURCE_PEER, SOURCE_ID, DESTINATION_ID, true);
        }
        else if (protocol == FNETestHooks::ParrotProtocol::P25) {
            accepted = FNETestHooks::processP25GrantRequest(
                harness.traffic, SOURCE_PEER, SOURCE_ID, DESTINATION_ID, true);
        }
        else {
            accepted = FNETestHooks::processNXDNGrantRequest(
                harness.traffic, SOURCE_PEER, SOURCE_ID, DESTINATION_ID, true);
        }
        REQUIRE(accepted);
        std::sort(writes.begin(), writes.end());
        CHECK(writes == std::vector<uint32_t>{ SOURCE_PEER, TARGET_PEER });
    }
}

TEST_CASE("FNE private-call grants support retries and reverse talker direction",
    "[fne][callhandler][routing][u2u][grants][continuation]")
{
    constexpr uint32_t SOURCE_PEER = 1001U;
    constexpr uint32_t TARGET_PEER = 1002U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t DESTINATION_ID = 2002U;

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::NXDN
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        FNEHarness harness;
        FNETestHooks::addPeer(harness.traffic, SOURCE_PEER, network::NET_STAT_RUNNING, true);
        FNETestHooks::addPeer(harness.traffic, TARGET_PEER, network::NET_STAT_RUNNING, true);
        harness.radios.addEntry(SOURCE_ID, true, "test source");
        harness.radios.addEntry(DESTINATION_ID, true, "test destination");
        FNETestHooks::registerP25Unit(harness.traffic, SOURCE_PEER, SOURCE_ID);
        FNETestHooks::registerP25Unit(harness.traffic, TARGET_PEER, DESTINATION_ID);

        auto request = [&](uint32_t peerId, uint32_t sourceId, uint32_t destinationId) {
            if (protocol == FNETestHooks::ParrotProtocol::DMR) {
                return FNETestHooks::processDMRGrantRequest(
                    harness.traffic, peerId, sourceId, destinationId, true);
            }
            if (protocol == FNETestHooks::ParrotProtocol::P25) {
                return FNETestHooks::processP25GrantRequest(
                    harness.traffic, peerId, sourceId, destinationId, true);
            }
            return FNETestHooks::processNXDNGrantRequest(
                harness.traffic, peerId, sourceId, destinationId, true);
        };

        std::vector<uint32_t> writes;
        FNETestHooks::capturePeerWrites(harness.traffic, writes);
        REQUIRE(request(SOURCE_PEER, SOURCE_ID, DESTINATION_ID));

        writes.clear();
        REQUIRE(request(SOURCE_PEER, SOURCE_ID, DESTINATION_ID));
        std::sort(writes.begin(), writes.end());
        CHECK(writes == std::vector<uint32_t>{ SOURCE_PEER, TARGET_PEER });

        writes.clear();
        REQUIRE(request(TARGET_PEER, DESTINATION_ID, SOURCE_ID));
        std::sort(writes.begin(), writes.end());
        CHECK(writes == std::vector<uint32_t>{ SOURCE_PEER, TARGET_PEER });
    }
}

TEST_CASE("FNE private-call flood reaches every authorized transit peer",
    "[fne][callhandler][routing][u2u][flood]")
{
    constexpr uint32_t SOURCE_PEER = 1001U;
    constexpr uint32_t ALLOWED_PEER_A = 1002U;
    constexpr uint32_t ALLOWED_PEER_B = 1003U;
    constexpr uint32_t DENIED_PEER = 1004U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t DESTINATION_ID = 2002U;

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::NXDN
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        FNEHarness harness;
        lookups::PeerListLookup peers("", 0U, true, false);
        for (uint32_t peerId : { SOURCE_PEER, ALLOWED_PEER_A, ALLOWED_PEER_B }) {
            lookups::PeerId peer(peerId, "allowed", "", false);
            peer.allowUnitToUnit(true);
            peers.addEntry(peerId, peer);
        }
        lookups::PeerId denied(DENIED_PEER, "denied", "", false);
        denied.allowUnitToUnit(false);
        peers.addEntry(DENIED_PEER, denied);
        harness.traffic.setLookups(&harness.radios, nullptr, &harness.talkgroups, &peers, nullptr, nullptr);
        FNETestHooks::configurePrivateCallRouting(harness.traffic, true, "flood", true, 300000U);

        FNETestHooks::addPeer(harness.traffic, SOURCE_PEER, network::NET_STAT_RUNNING, true);
        FNETestHooks::addPeer(harness.traffic, ALLOWED_PEER_A, network::NET_STAT_RUNNING, true);
        FNETestHooks::addPeer(harness.traffic, ALLOWED_PEER_B, network::NET_STAT_RUNNING, true);
        FNETestHooks::addPeer(harness.traffic, DENIED_PEER, network::NET_STAT_RUNNING, true);
        FNETestHooks::registerP25Unit(harness.traffic, ALLOWED_PEER_A, 2901U);
        FNETestHooks::registerP25Unit(harness.traffic, ALLOWED_PEER_B, 2902U);
        harness.radios.addEntry(SOURCE_ID, true, "test source");
        harness.radios.addEntry(DESTINATION_ID, true, "test destination");

        std::vector<uint32_t> writes;
        FNETestHooks::capturePeerWrites(harness.traffic, writes);
        bool accepted = false;
        if (protocol == FNETestHooks::ParrotProtocol::DMR) {
            accepted = FNETestHooks::processDMRGrantRequest(
                harness.traffic, SOURCE_PEER, SOURCE_ID, DESTINATION_ID, true);
        }
        else if (protocol == FNETestHooks::ParrotProtocol::P25) {
            accepted = FNETestHooks::processP25GrantRequest(
                harness.traffic, SOURCE_PEER, SOURCE_ID, DESTINATION_ID, true);
        }
        else {
            accepted = FNETestHooks::processNXDNGrantRequest(
                harness.traffic, SOURCE_PEER, SOURCE_ID, DESTINATION_ID, true);
        }

        REQUIRE(accepted);
        std::sort(writes.begin(), writes.end());
        CHECK(writes == std::vector<uint32_t>{ SOURCE_PEER, ALLOWED_PEER_A, ALLOWED_PEER_B });
    }
}

TEST_CASE("FNE P25 Phase 2 private voice honors known routes and flood policy",
    "[fne][callhandler][routing][u2u][flood][p25p2]")
{
    constexpr uint32_t SOURCE_PEER = 1001U;
    constexpr uint32_t TARGET_PEER = 1002U;
    constexpr uint32_t OTHER_PEER = 1003U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t DESTINATION_ID = 2002U;

    SECTION("known destination selects only its registered peer") {
        FNEHarness harness;
        FNETestHooks::addPeer(harness.traffic, SOURCE_PEER, network::NET_STAT_RUNNING, true);
        FNETestHooks::addPeer(harness.traffic, TARGET_PEER, network::NET_STAT_RUNNING, true);
        FNETestHooks::addPeer(harness.traffic, OTHER_PEER, network::NET_STAT_RUNNING, true);
        harness.radios.addEntry(SOURCE_ID, true, "test source");
        harness.radios.addEntry(DESTINATION_ID, true, "test destination");
        FNETestHooks::registerP25Unit(harness.traffic, TARGET_PEER, DESTINATION_ID);

        std::vector<uint32_t> writes;
        FNETestHooks::capturePeerWrites(harness.traffic, writes);
        REQUIRE(FNETestHooks::processP25P2PrivateFrame(
            harness.traffic, SOURCE_PEER, SOURCE_ID, DESTINATION_ID, 201U));
        CHECK(writes == std::vector<uint32_t>{ TARGET_PEER });
    }

    SECTION("unknown destination floods to authorized peers") {
        FNEHarness harness;
        FNETestHooks::configurePrivateCallRouting(harness.traffic, true, "flood", true, 300000U);
        FNETestHooks::addPeer(harness.traffic, SOURCE_PEER, network::NET_STAT_RUNNING, true);
        FNETestHooks::addPeer(harness.traffic, TARGET_PEER, network::NET_STAT_RUNNING, true);
        FNETestHooks::addPeer(harness.traffic, OTHER_PEER, network::NET_STAT_RUNNING, true);
        harness.radios.addEntry(SOURCE_ID, true, "test source");
        harness.radios.addEntry(DESTINATION_ID, true, "test destination");

        std::vector<uint32_t> writes;
        FNETestHooks::capturePeerWrites(harness.traffic, writes);
        REQUIRE(FNETestHooks::processP25P2PrivateFrame(
            harness.traffic, SOURCE_PEER, SOURCE_ID, DESTINATION_ID, 202U));
        std::sort(writes.begin(), writes.end());
        CHECK(writes == std::vector<uint32_t>{ TARGET_PEER, OTHER_PEER });
    }
}

TEST_CASE("FNE private-call routing denies an unauthorized destination peer",
    "[fne][callhandler][routing][u2u][egress]")
{
    constexpr uint32_t SOURCE_PEER = 1001U;
    constexpr uint32_t TARGET_PEER = 1002U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t DESTINATION_ID = 2002U;

    FNEHarness harness;
    lookups::PeerListLookup peers("", 0U, true, false);
    lookups::PeerId source(SOURCE_PEER, "source", "", false);
    source.allowUnitToUnit(true);
    peers.addEntry(SOURCE_PEER, source);
    lookups::PeerId target(TARGET_PEER, "target", "", false);
    target.allowUnitToUnit(false);
    peers.addEntry(TARGET_PEER, target);
    harness.traffic.setLookups(&harness.radios, nullptr, &harness.talkgroups, &peers, nullptr, nullptr);
    FNETestHooks::addPeer(harness.traffic, SOURCE_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, TARGET_PEER, network::NET_STAT_RUNNING, true);
    harness.radios.addEntry(SOURCE_ID, true, "test source");
    harness.radios.addEntry(DESTINATION_ID, true, "test destination");
    FNETestHooks::registerP25Unit(harness.traffic, TARGET_PEER, DESTINATION_ID);

    CHECK_FALSE(FNETestHooks::isUnitRouteAvailable(harness.traffic, DESTINATION_ID));
    CHECK_FALSE(FNETestHooks::processDMRGrantRequest(
        harness.traffic, SOURCE_PEER, SOURCE_ID, DESTINATION_ID, true));
    CHECK_FALSE(FNETestHooks::processP25GrantRequest(
        harness.traffic, SOURCE_PEER, SOURCE_ID, DESTINATION_ID, true));
    CHECK_FALSE(FNETestHooks::processNXDNGrantRequest(
        harness.traffic, SOURCE_PEER, SOURCE_ID, DESTINATION_ID, true));
}

TEST_CASE("FNE P25 uses the explicit U2U flag for late-entry voice", "[fne][callhandler][routing][u2u]")
{
    constexpr uint32_t PEER_ID = 1001U;
    constexpr uint32_t SOURCE_ID = 5519007U;
    constexpr uint32_t DESTINATION_ID = 5519001U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, PEER_ID, network::NET_STAT_RUNNING, true);
    harness.radios.addEntry(SOURCE_ID, true, "test source");
    harness.radios.addEntry(DESTINATION_ID, true, "test destination");
    FNETestHooks::registerP25Unit(harness.traffic, PEER_ID, DESTINATION_ID);

    CHECK(FNETestHooks::validateP25IndividualCall(
        harness.traffic, PEER_ID, SOURCE_ID, DESTINATION_ID));

    FNETestHooks::disallowU2U(harness.traffic, true);
    CHECK_FALSE(FNETestHooks::validateP25IndividualCall(
        harness.traffic, PEER_ID, SOURCE_ID, DESTINATION_ID));
}

TEST_CASE("FNE DMR individual grant demand targets the called unit site",
    "[fne][callhandler][routing][u2u][dmr]")
{
    constexpr uint32_t SOURCE_PEER = 1001U;
    constexpr uint32_t SOURCE_SITE = 1002U;
    constexpr uint32_t TARGET_SITE = 1003U;
    constexpr uint32_t OTHER_SITE = 1004U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t DESTINATION_ID = 2002U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, SOURCE_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, SOURCE_SITE, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, TARGET_SITE, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, OTHER_SITE, network::NET_STAT_RUNNING, true);
    harness.radios.addEntry(SOURCE_ID, true, "test source");
    harness.radios.addEntry(DESTINATION_ID, true, "test destination");
    FNETestHooks::registerP25Unit(harness.traffic, SOURCE_SITE, SOURCE_ID);
    FNETestHooks::registerP25Unit(harness.traffic, TARGET_SITE, DESTINATION_ID);

    std::vector<uint32_t> writes;
    FNETestHooks::capturePeerWrites(harness.traffic, writes);
    REQUIRE(FNETestHooks::processDMRGrantRequest(
        harness.traffic, SOURCE_PEER, SOURCE_ID, DESTINATION_ID, true));
    std::sort(writes.begin(), writes.end());
    CHECK(writes == std::vector<uint32_t>{ SOURCE_PEER, TARGET_SITE });
}

TEST_CASE("FNE grant release requires the originating peer and matching call",
    "[fne][callhandler][grant][release]")
{
    constexpr uint32_t OWNER_PEER = 1001U;
    constexpr uint32_t OTHER_PEER = 1002U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t TALK_GROUP = 3100U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, OWNER_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, OTHER_PEER, network::NET_STAT_RUNNING, true);
    harness.radios.addEntry(SOURCE_ID, true, "test source");
    harness.talkgroups.addEntry(TALK_GROUP, 1U, true, false);

    REQUIRE(FNETestHooks::processP25GrantRequest(
        harness.traffic, OWNER_PEER, SOURCE_ID, TALK_GROUP, false));
    CHECK_FALSE(FNETestHooks::processGrantRelease(
        harness.traffic, OTHER_PEER, SOURCE_ID, TALK_GROUP, false));
    CHECK_FALSE(FNETestHooks::processGrantRelease(
        harness.traffic, OWNER_PEER, SOURCE_ID + 1U, TALK_GROUP, false));
    CHECK_FALSE(FNETestHooks::processGrantRelease(
        harness.traffic, OWNER_PEER, SOURCE_ID, TALK_GROUP, true));
    CHECK(FNETestHooks::processGrantRelease(
        harness.traffic, OWNER_PEER, SOURCE_ID, TALK_GROUP, false));
    CHECK_FALSE(FNETestHooks::processGrantRelease(
        harness.traffic, OWNER_PEER, SOURCE_ID, TALK_GROUP, false));
}

TEST_CASE("FNE grant release resolves reverse U2U direction",
    "[fne][callhandler][grant][release][u2u]")
{
    constexpr uint32_t OWNER_PEER = 1001U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t DESTINATION_ID = 2002U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, OWNER_PEER, network::NET_STAT_RUNNING, true);
    harness.radios.addEntry(SOURCE_ID, true, "test source");
    harness.radios.addEntry(DESTINATION_ID, true, "test destination");
    FNETestHooks::registerP25Unit(harness.traffic, OWNER_PEER, DESTINATION_ID);

    REQUIRE(FNETestHooks::processP25GrantRequest(
        harness.traffic, OWNER_PEER, SOURCE_ID, DESTINATION_ID, true));
    CHECK(FNETestHooks::processGrantRelease(
        harness.traffic, OWNER_PEER, DESTINATION_ID, SOURCE_ID, true));
}

TEST_CASE("FNE failed grant commit releases the reserved grant",
    "[fne][callhandler][grant][release][failed]")
{
    constexpr uint32_t OWNER_PEER = 1001U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t TALK_GROUP = 3100U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, OWNER_PEER, network::NET_STAT_RUNNING, true);
    harness.radios.addEntry(SOURCE_ID, true, "test source");
    harness.talkgroups.addEntry(TALK_GROUP, 1U, true, false);

    REQUIRE(FNETestHooks::processP25GrantRequest(
        harness.traffic, OWNER_PEER, SOURCE_ID, TALK_GROUP, false));
    CHECK(FNETestHooks::processGrantRelease(
        harness.traffic, OWNER_PEER, SOURCE_ID, TALK_GROUP, false, true));
    CHECK_FALSE(FNETestHooks::processGrantRelease(
        harness.traffic, OWNER_PEER, SOURCE_ID, TALK_GROUP, false, true));
}

TEST_CASE("FNE DMR group grant demand retains group peer routing",
    "[fne][callhandler][routing][group][dmr]")
{
    constexpr uint32_t SOURCE_PEER = 1001U;
    constexpr uint32_t SITE_A = 1002U;
    constexpr uint32_t SITE_B = 1003U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t TALK_GROUP = 3100U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, SOURCE_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, SITE_A, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, SITE_B, network::NET_STAT_RUNNING, true);
    harness.radios.addEntry(SOURCE_ID, true, "test source");
    harness.talkgroups.addEntry(TALK_GROUP, 1U, true, false);
    FNETestHooks::addGroupAffiliation(harness.traffic, SITE_A, SOURCE_ID, TALK_GROUP);
    FNETestHooks::addGroupAffiliation(harness.traffic, SITE_B, SOURCE_ID, TALK_GROUP);

    std::vector<uint32_t> writes;
    FNETestHooks::capturePeerWrites(harness.traffic, writes);
    REQUIRE(FNETestHooks::processDMRGrantRequest(
        harness.traffic, SOURCE_PEER, SOURCE_ID, TALK_GROUP, false));
    std::sort(writes.begin(), writes.end());
    CHECK(writes == std::vector<uint32_t>{ SOURCE_PEER, SITE_A, SITE_B });
}

TEST_CASE("FNE NXDN individual grant demand targets the called unit site",
    "[fne][callhandler][routing][u2u][nxdn]")
{
    constexpr uint32_t SOURCE_PEER = 1001U;
    constexpr uint32_t SOURCE_SITE = 1002U;
    constexpr uint32_t TARGET_SITE = 1003U;
    constexpr uint32_t OTHER_SITE = 1004U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t DESTINATION_ID = 2002U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, SOURCE_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, SOURCE_SITE, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, TARGET_SITE, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, OTHER_SITE, network::NET_STAT_RUNNING, true);
    harness.radios.addEntry(SOURCE_ID, true, "test source");
    harness.radios.addEntry(DESTINATION_ID, true, "test destination");
    FNETestHooks::registerP25Unit(harness.traffic, SOURCE_SITE, SOURCE_ID);
    FNETestHooks::registerP25Unit(harness.traffic, TARGET_SITE, DESTINATION_ID);

    std::vector<uint32_t> writes;
    FNETestHooks::capturePeerWrites(harness.traffic, writes);
    REQUIRE(FNETestHooks::processNXDNGrantRequest(
        harness.traffic, SOURCE_PEER, SOURCE_ID, DESTINATION_ID, true));
    std::sort(writes.begin(), writes.end());
    CHECK(writes == std::vector<uint32_t>{ SOURCE_PEER, TARGET_SITE });
}

TEST_CASE("FNE NXDN group grant demand retains group peer routing",
    "[fne][callhandler][routing][group][nxdn]")
{
    constexpr uint32_t SOURCE_PEER = 1001U;
    constexpr uint32_t SITE_A = 1002U;
    constexpr uint32_t SITE_B = 1003U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t TALK_GROUP = 3100U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, SOURCE_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, SITE_A, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, SITE_B, network::NET_STAT_RUNNING, true);
    harness.radios.addEntry(SOURCE_ID, true, "test source");
    harness.talkgroups.addEntry(TALK_GROUP, 1U, true, false);
    FNETestHooks::addGroupAffiliation(harness.traffic, SITE_A, SOURCE_ID, TALK_GROUP);
    FNETestHooks::addGroupAffiliation(harness.traffic, SITE_B, SOURCE_ID, TALK_GROUP);

    std::vector<uint32_t> writes;
    FNETestHooks::capturePeerWrites(harness.traffic, writes);
    REQUIRE(FNETestHooks::processNXDNGrantRequest(
        harness.traffic, SOURCE_PEER, SOURCE_ID, TALK_GROUP, false));
    std::sort(writes.begin(), writes.end());
    CHECK(writes == std::vector<uint32_t>{ SOURCE_PEER, SITE_A, SITE_B });
}

TEST_CASE("FNE call handlers validate source radios and group state", "[fne][callhandler][validation]")
{
    constexpr uint32_t PEER_ID = 1001U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t TALK_GROUP = 3100U;
    constexpr uint32_t INVALID_TALK_GROUP = 3200U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, PEER_ID, network::NET_STAT_RUNNING, true);
    std::vector<uint32_t> rejectedWrites;
    FNETestHooks::capturePeerWrites(harness.traffic, rejectedWrites);
    harness.radios.addEntry(SOURCE_ID, true, "test source");
    harness.talkgroups.addEntry(TALK_GROUP, 1U, true, false);

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN,
        FNETestHooks::ParrotProtocol::ANALOG
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        CHECK(FNETestHooks::validateGroupCall(
            harness.traffic, protocol, PEER_ID, SOURCE_ID, TALK_GROUP));
        CHECK_FALSE(FNETestHooks::validateGroupCall(
            harness.traffic, protocol, PEER_ID, SOURCE_ID, INVALID_TALK_GROUP));
    }

    harness.talkgroups.addEntry(TALK_GROUP, 1U, false, false);
    harness.radios.addEntry(SOURCE_ID, false, "disabled source");
    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        CHECK_FALSE(FNETestHooks::validateGroupCall(
            harness.traffic, protocol, PEER_ID, SOURCE_ID, TALK_GROUP));
    }
}

TEST_CASE("FNE digital call handlers enforce talkgroup encryption strapping",
    "[fne][callhandler][strapping]")
{
    constexpr uint32_t PEER_ID = 1001U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t TALK_GROUP = 3100U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, PEER_ID, network::NET_STAT_RUNNING, true);
    harness.radios.addEntry(SOURCE_ID, true, "test source");

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::NXDN
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));

        harness.talkgroups.addEntry(TALK_GROUP, 1U, true, false, false,
            lookups::TG_STRAPPING_SELECTABLE);
        CHECK(FNETestHooks::validateGroupCall(
            harness.traffic, protocol, PEER_ID, SOURCE_ID, TALK_GROUP, 1U, false));
        CHECK(FNETestHooks::validateGroupCall(
            harness.traffic, protocol, PEER_ID, SOURCE_ID, TALK_GROUP, 1U, true));

        harness.talkgroups.addEntry(TALK_GROUP, 1U, true, false, false,
            lookups::TG_STRAPPING_STRAPPED);
        CHECK_FALSE(FNETestHooks::validateGroupCall(
            harness.traffic, protocol, PEER_ID, SOURCE_ID, TALK_GROUP, 1U, false));
        CHECK(FNETestHooks::validateGroupCall(
            harness.traffic, protocol, PEER_ID, SOURCE_ID, TALK_GROUP, 1U, true));

        harness.talkgroups.addEntry(TALK_GROUP, 1U, true, false, false,
            lookups::TG_STRAPPING_CLEAR);
        CHECK(FNETestHooks::validateGroupCall(
            harness.traffic, protocol, PEER_ID, SOURCE_ID, TALK_GROUP, 1U, false));
        CHECK_FALSE(FNETestHooks::validateGroupCall(
            harness.traffic, protocol, PEER_ID, SOURCE_ID, TALK_GROUP, 1U, true));
    }
}

TEST_CASE("FNE analog handler preserves the individual-call flag", "[fne][callhandler][analog][u2u]")
{
    constexpr uint32_t PEER_ID = 1001U;
    constexpr uint32_t SOURCE_ID = 2001U;
    constexpr uint32_t DESTINATION_ID = 2002U;
    constexpr uint32_t STREAM_ID = 100U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, PEER_ID, network::NET_STAT_RUNNING, true);
    FNETestHooks::disallowU2U(harness.traffic, true);

    std::vector<uint8_t> frame(network::ANALOG_PACKET_LENGTH, 0U);
    SET_UINT24(SOURCE_ID, frame.data(), 5U);
    SET_UINT24(DESTINATION_ID, frame.data(), 8U);
    frame[15U] = 0x40U | analog::defines::AudioFrameType::VOICE;

    CHECK_FALSE(harness.traffic.analogTrafficHandler()->processFrame(
        frame.data(), (uint32_t)frame.size(), PEER_ID, PEER_ID, 1U, STREAM_ID));
}

TEST_CASE("FNE call handlers reject truncated protocol frames", "[fne][callhandler][validation][security]")
{
    constexpr uint32_t PEER_ID = 1001U;

    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, PEER_ID, network::NET_STAT_RUNNING, true);

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN,
        FNETestHooks::ParrotProtocol::ANALOG
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        CHECK_FALSE(FNETestHooks::processTruncatedFrame(harness.traffic, protocol, PEER_ID));
    }
}

TEST_CASE("FNE parrot playback permits always-send and console peers", "[fne][parrot][routing]")
{
    constexpr uint32_t PARROT_TG = 3100U;
    constexpr uint32_t ALWAYS_SEND_PEER = 1001U;
    constexpr uint32_t CONSOLE_PEER = 1002U;
    constexpr uint32_t UNAFFILIATED_PEER = 1003U;

    FNEHarness harness;
    harness.talkgroups.addEntry(PARROT_TG, 0U, true, true);
    lookups::TalkgroupRuleGroupVoice talkgroup = harness.talkgroups.find(PARROT_TG);
    lookups::TalkgroupRuleConfig config = talkgroup.config();
    config.alwaysSend({ ALWAYS_SEND_PEER });
    talkgroup.config(config);
    harness.talkgroups.addEntry(talkgroup);

    FNETestHooks::addPeer(harness.traffic, ALWAYS_SEND_PEER, network::NET_STAT_RUNNING, true);
    network::FNEPeerConnection& console = FNETestHooks::addPeer(
        harness.traffic, CONSOLE_PEER, network::NET_STAT_RUNNING, true);
    console.peerClass(network::PEER_CONN_CLASS_CONSOLE);
    FNETestHooks::addPeer(harness.traffic, UNAFFILIATED_PEER, network::NET_STAT_RUNNING, true);

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN,
        FNETestHooks::ParrotProtocol::ANALOG
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        std::vector<uint32_t> destinations;
        FNETestHooks::capturePeerWrites(harness.traffic, destinations);

        FNETestHooks::playbackParrotFrame(harness.traffic, protocol,
            UNAFFILIATED_PEER, 2003U, PARROT_TG);

        std::sort(destinations.begin(), destinations.end());
        REQUIRE(destinations == std::vector<uint32_t>{ ALWAYS_SEND_PEER, CONSOLE_PEER });
    }
}

TEST_CASE("FNE parrot playback blocks excluded peers", "[fne][parrot][routing]")
{
    constexpr uint32_t PARROT_TG = 3100U;
    constexpr uint32_t PERMITTED_PEER = 1001U;
    constexpr uint32_t EXCLUDED_PEER = 1002U;

    FNEHarness harness;
    harness.talkgroups.addEntry(PARROT_TG, 0U, true, false);
    lookups::TalkgroupRuleGroupVoice talkgroup = harness.talkgroups.find(PARROT_TG);
    lookups::TalkgroupRuleConfig config = talkgroup.config();
    config.exclusion({ EXCLUDED_PEER });
    config.alwaysSend({ EXCLUDED_PEER });
    talkgroup.config(config);
    harness.talkgroups.addEntry(talkgroup);

    FNETestHooks::addPeer(harness.traffic, PERMITTED_PEER, network::NET_STAT_RUNNING, true);
    network::FNEPeerConnection& excluded = FNETestHooks::addPeer(
        harness.traffic, EXCLUDED_PEER, network::NET_STAT_RUNNING, true);
    excluded.peerClass(network::PEER_CONN_CLASS_CONSOLE);
    FNETestHooks::addGroupAffiliation(harness.traffic, PERMITTED_PEER, 2001U, PARROT_TG);
    FNETestHooks::addGroupAffiliation(harness.traffic, EXCLUDED_PEER, 2002U, PARROT_TG);

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN,
        FNETestHooks::ParrotProtocol::ANALOG
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        std::vector<uint32_t> destinations;
        FNETestHooks::capturePeerWrites(harness.traffic, destinations);

        FNETestHooks::playbackParrotFrame(harness.traffic, protocol,
            PERMITTED_PEER, 2001U, PARROT_TG);

        REQUIRE(destinations == std::vector<uint32_t>{ PERMITTED_PEER });
    }
}

TEST_CASE("FNE parrot playback honors peer inclusion lists", "[fne][parrot][routing]")
{
    constexpr uint32_t PARROT_TG = 3100U;
    constexpr uint32_t INCLUDED_PEER = 1001U;
    constexpr uint32_t OTHER_PEER = 1002U;

    FNEHarness harness;
    harness.talkgroups.addEntry(PARROT_TG, 0U, true, false);
    lookups::TalkgroupRuleGroupVoice talkgroup = harness.talkgroups.find(PARROT_TG);
    lookups::TalkgroupRuleConfig config = talkgroup.config();
    config.inclusion({ INCLUDED_PEER });
    config.alwaysSend({ OTHER_PEER });
    talkgroup.config(config);
    harness.talkgroups.addEntry(talkgroup);

    FNETestHooks::addPeer(harness.traffic, INCLUDED_PEER, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, OTHER_PEER, network::NET_STAT_RUNNING, true);

    const std::vector<FNETestHooks::ParrotProtocol> protocols = {
        FNETestHooks::ParrotProtocol::DMR,
        FNETestHooks::ParrotProtocol::P25,
        FNETestHooks::ParrotProtocol::P25P2,
        FNETestHooks::ParrotProtocol::NXDN,
        FNETestHooks::ParrotProtocol::ANALOG
    };

    for (FNETestHooks::ParrotProtocol protocol : protocols) {
        CAPTURE(static_cast<int>(protocol));
        std::vector<uint32_t> destinations;
        FNETestHooks::capturePeerWrites(harness.traffic, destinations);

        FNETestHooks::playbackParrotFrame(harness.traffic, protocol,
            OTHER_PEER, 2002U, PARROT_TG);

        REQUIRE(destinations == std::vector<uint32_t>{ INCLUDED_PEER });
    }
}

TEST_CASE("FNE P25 filtered terminators honor peer routing lists", "[fne][callhandler][p25][routing]")
{
    constexpr uint32_t TALK_GROUP = 3100U;
    constexpr uint32_t INCLUDED_PEER = 1001U;
    constexpr uint32_t EXCLUDED_PEER = 1002U;
    constexpr uint32_t OTHER_PEER = 1003U;

    FNEHarness harness;
    harness.talkgroups.addEntry(TALK_GROUP, 0U, true, false);
    lookups::TalkgroupRuleGroupVoice talkgroup = harness.talkgroups.find(TALK_GROUP);
    lookups::TalkgroupRuleConfig config = talkgroup.config();
    config.inclusion({ INCLUDED_PEER });
    config.exclusion({ EXCLUDED_PEER });
    talkgroup.config(config);
    harness.talkgroups.addEntry(talkgroup);
    FNETestHooks::filterTerminators(harness.traffic, true);

    CHECK(FNETestHooks::isP25TerminatorPeerPermitted(
        harness.traffic, INCLUDED_PEER, TALK_GROUP));
    CHECK_FALSE(FNETestHooks::isP25TerminatorPeerPermitted(
        harness.traffic, EXCLUDED_PEER, TALK_GROUP));
    CHECK_FALSE(FNETestHooks::isP25TerminatorPeerPermitted(
        harness.traffic, OTHER_PEER, TALK_GROUP));
}

TEST_CASE("Affiliation snapshots replace prior state", "[fne][affiliations]")
{
    lookups::AffiliationLookup affiliations("test-affiliations", nullptr, false);
    affiliations.groupAff(1001U, 3100U);
    affiliations.groupAff(1002U, 3200U);

    std::unordered_map<uint32_t, uint32_t> replacement = {
        { 1002U, 3300U },
        { 1003U, 3400U }
    };
    affiliations.replaceGroupAffiliations(replacement);

    REQUIRE(affiliations.grpAffTable() == replacement);

    affiliations.replaceGroupAffiliations({});
    REQUIRE(affiliations.grpAffTable().empty());
}

TEST_CASE("Unit registration snapshots replace prior state", "[fne][registrations]")
{
    lookups::AffiliationLookup registrations("test-registrations", nullptr, false);
    registrations.unitReg(1001U);
    registrations.unitReg(1002U);

    registrations.replaceUnitRegistrations({ 1002U, 1003U, 1003U });

    REQUIRE(registrations.unitRegTable() == std::vector<uint32_t>{ 1002U, 1003U });

    registrations.replaceUnitRegistrations({});
    REQUIRE(registrations.unitRegTable().empty());
}

TEST_CASE("FNE test hooks expose peer connection state", "[fne][hooks]")
{
    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, 1001U, network::NET_STAT_WAITING_AUTHORISATION);

    REQUIRE(FNETestHooks::hasPeer(harness.traffic, 1001U));
    REQUIRE(FNETestHooks::peerCount(harness.traffic) == 1U);
    REQUIRE(FNETestHooks::peerState(harness.traffic, 1001U) == network::NET_STAT_WAITING_AUTHORISATION);
}

TEST_CASE("FNE peer references remain valid after registry removal", "[fne][hooks][concurrency]")
{
    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, 1001U, network::NET_STAT_RUNNING, true);

    std::shared_ptr<network::FNEPeerConnection> retained =
        FNETestHooks::retainPeer(harness.traffic, 1001U);
    REQUIRE(retained != nullptr);

    FNETestHooks::removePeer(harness.traffic, 1001U);

    REQUIRE_FALSE(FNETestHooks::hasPeer(harness.traffic, 1001U));
    REQUIRE(FNETestHooks::peerCount(harness.traffic) == 0U);
    REQUIRE(retained->id() == 1001U);
    REQUIRE(retained->connectionState() == network::NET_STAT_RUNNING);
}

TEST_CASE("FNE multi-key requests use a bounded KMM Modify Key keyset", "[fne][network][tek]")
{
    using network::BaseNetwork;
    using namespace network::NET_FUNC;

    const auto packet = FNEHarness::makeTEKBatch(0x010203U, 0x84U, { 0x1234U, 0x5678U });
    // Independent wire image: source RID, decryption instructions, then two ID-only TEKs.
    std::vector<uint8_t> expected(11U, 0U);
    expected.insert(expected.end(), {
        0x13U, 0U, 26U, 0U, 0U, 0U, 0U, 1U, 2U, 3U,
        0U, 0x84U, 0U, 0U, 0U, 0x84U, 0U, 2U,
        0U, 0U, 0U, 0x12U, 0x34U,
        0U, 0U, 0U, 0x56U, 0x78U, 0U
    });
    REQUIRE(packet == expected);
    REQUIRE(BaseNetwork::validMultiKeyPacket(MULTI_KEY_REQ, packet.data(), packet.size()));
    CHECK_FALSE(BaseNetwork::validMultiKeyPacket(MULTI_KEY_RSP, packet.data(), packet.size()));
    CHECK_FALSE(BaseNetwork::validMultiKeyPacket(KEY_REQ, packet.data(), packet.size()));
    CHECK_FALSE(BaseNetwork::validMultiKeyPacket(MULTI_KEY_REQ, nullptr, packet.size()));

    for (int length = 0; length < static_cast<int>(packet.size()); ++length)
        CHECK_FALSE(BaseNetwork::validMultiKeyPacket(MULTI_KEY_REQ, packet.data(), length));

    // Reject incorrect headers, key material, named keys and nonzero SLNs.
    for (uint32_t offset : { 11U, 13U, 14U, 21U, 22U, 24U, 25U, 26U, 27U, 28U, 29U, 31U, 34U }) {
        CAPTURE(offset);
        auto invalid = packet;
        invalid[offset] ^= 1U;
        CHECK_FALSE(BaseNetwork::validMultiKeyPacket(MULTI_KEY_REQ, invalid.data(), invalid.size()));
    }

    for (uint8_t algId : { 0U, 0x80U }) {
        const auto invalid = FNEHarness::makeTEKBatch(1U, algId, { 1U });
        CHECK_FALSE(BaseNetwork::validMultiKeyPacket(MULTI_KEY_REQ, invalid.data(), invalid.size()));
    }
    for (const auto& ids : std::vector<std::vector<uint16_t>>{ {}, { 0U }, { 1U, 1U } }) {
        const auto invalid = FNEHarness::makeTEKBatch(1U, 0x84U, ids);
        CHECK_FALSE(BaseNetwork::validMultiKeyPacket(MULTI_KEY_REQ, invalid.data(), invalid.size()));
    }

    std::vector<uint16_t> ids;
    for (uint16_t count = 1U; count <= 17U; ++count) {
        CAPTURE(count);
        ids.push_back(0xFFFFU - count + 1U);
        const auto batch = FNEHarness::makeTEKBatch(0U, 0x84U, ids);
        REQUIRE(batch.size() == 30U + 5U * count);
        CHECK(BaseNetwork::validMultiKeyPacket(MULTI_KEY_REQ, batch.data(), batch.size()) == (count <= 16U));
    }
}

TEST_CASE("FNE checks multi-key permissions before lookup and replies with one TEK keyset", "[fne][network][tek]")
{
    class TestKeys final : public CryptoContainer {
    public:
        using CryptoContainer::CryptoContainer;
        std::vector<uint32_t> requested;
        EKCKeyItem find(uint32_t kid) override
        {
            requested.push_back(kid);
            EKCKeyItem item;
            item.kId(kid);
            item.algId(P25DEF::ALGO_AES_256);
            item.keyMaterial(std::string(64U, 'A'));
            return item;
        }
    };

    lookups::PeerListLookup peers("", 0U, false, false);
    TestKeys keys("", "", "", false, 0U, false);
    FNEHarness harness;
    harness.traffic.setLookups(&harness.radios, nullptr, &harness.talkgroups, &peers, &keys, nullptr);
    harness.radios.addEntry(2001U, true, "test", "", true, false, { 11U, 13U });
    FNETestHooks::addPeer(harness.traffic, 1001U, network::NET_STAT_RUNNING, true);
    std::vector<uint32_t> recipients;
    std::vector<uint8_t> payload;
    uint8_t function = network::NET_FUNC::ILLEGAL;
    uint8_t subFunction = network::NET_SUBFUNC::NOP;
    FNETestHooks::capturePeerPayloadWrite(harness.traffic, payload, function, subFunction, &recipients);
    using network::BaseNetwork;
    const std::vector<uint16_t> kids = { 11U, 12U, 13U };
    harness.radios.addEntry(2002U, false, "disabled", "", true);
    harness.radios.addEntry(2003U, true, "denied", "", false);
    for (uint32_t rid : { 2002U, 2003U, 2004U }) {
        auto denied = FNEHarness::makeTEKBatch(rid, P25DEF::ALGO_AES_256, kids);
        FNETestHooks::dispatchTraffic(harness.traffic, network::NET_FUNC::MULTI_KEY_REQ,
            network::NET_SUBFUNC::NOP, 1001U, denied);
        CHECK(keys.requested.empty());
        CHECK(recipients.empty());
    }

    auto packet = FNEHarness::makeTEKBatch(2001U, P25DEF::ALGO_AES_256, kids);
    FNETestHooks::dispatchTraffic(harness.traffic, network::NET_FUNC::MULTI_KEY_REQ,
        network::NET_SUBFUNC::NOP, 1001U, packet);
    REQUIRE(keys.requested == std::vector<uint32_t>{ 11U, 13U });
    REQUIRE(recipients == std::vector<uint32_t>{ 1001U });
    REQUIRE(function == network::NET_FUNC::MULTI_KEY_RSP);
    REQUIRE(BaseNetwork::validMultiKeyPacket(function, payload.data(), payload.size()));
    CHECK_FALSE(BaseNetwork::validMultiKeyPacket(network::NET_FUNC::MULTI_KEY_REQ, payload.data(), payload.size()));
    p25::kmm::KMMModifyKey response;
    REQUIRE(response.decode(payload.data() + 11U));
    auto items = response.getKeysetItem().keys();
    REQUIRE(items.size() == 2U);
    CHECK(items[0].kId() == 11U);
    CHECK(items[1].kId() == 13U);
    CHECK_FALSE(BaseNetwork::validMultiKeyPacket(function, payload.data(), payload.size() - 1U));
    payload[11U + 17U] = 17U;
    CHECK_FALSE(BaseNetwork::validMultiKeyPacket(function, payload.data(), payload.size()));
    payload[11U + 17U] = 2U;
    payload[11U + 15U] = P25DEF::ALGO_AES_128;
    CHECK_FALSE(BaseNetwork::validMultiKeyPacket(function, payload.data(), payload.size()));
}

TEST_CASE("FNE forwards replica TEK responses only to the requesting peers",
    "[fne][network][replication][tek]")
{
    constexpr uint32_t PEER_A = 1001U;
    constexpr uint32_t PEER_B = 1002U;
    constexpr uint32_t RID = 2001U;
    constexpr uint16_t FIRST = 11U;
    constexpr uint16_t SECOND = 12U;
    constexpr uint8_t ALG = P25DEF::ALGO_AES_256;

    lookups::PeerListLookup peers("", 0U, false, false);
    CryptoContainer keys("", "", "", false, 0U, false);
    FNEHarness harness;
    harness.traffic.setLookups(&harness.radios, nullptr, &harness.talkgroups, &peers, &keys, nullptr);
    harness.radios.addEntry(RID, true, "test", "", true, false, { FIRST, SECOND });
    FNETestHooks::addPeer(harness.traffic, PEER_A, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, PEER_B, network::NET_STAT_RUNNING, true);

    // Keep the upstream socket closed and inject responses in a deterministic order.
    network::PeerNetwork upstream("127.0.0.1", 62041U, 0U, 888888U,
        "test-password", true, false, true, true, true, true, true, true,
        true, true, false, false);
    FNETestHooks::enableReplicaPeer(upstream);
    FNETestHooks::setUpstreamPeer(harness.host, upstream.getPeerId(), &upstream);
    std::shared_ptr<void> cleanup(nullptr, [&](void*) {
        FNETestHooks::setUpstreamPeer(harness.host, upstream.getPeerId(), nullptr);
    });

    auto request = [&](uint32_t peerId, uint16_t kId) {
        p25::kmm::KMMModifyKey cmd;
        cmd.setSrcLLId(RID);
        cmd.setAlgId(ALG);
        cmd.setKId(kId);
        p25::kmm::KeysetItem ks;
        ks.algId(ALG);
        ks.keyLength(P25DEF::MAX_ENC_KEY_LENGTH_BYTES);
        cmd.setKeysetItem(ks);
        std::vector<uint8_t> packet(11U + cmd.fullLength(), 0U);
        cmd.encode(packet.data() + 11U);
        FNETestHooks::dispatchTraffic(harness.traffic, network::NET_FUNC::KEY_REQ,
            network::NET_SUBFUNC::NOP, peerId, packet);
    };

    std::vector<uint32_t> recipients;
    std::vector<uint8_t> payload;
    uint8_t function = network::NET_FUNC::ILLEGAL;
    uint8_t subFunction = network::NET_SUBFUNC::NOP;
    FNETestHooks::capturePeerPayloadWrite(harness.traffic, payload, function, subFunction, &recipients);
    auto respond = [&](uint16_t kId, uint8_t algId = P25DEF::ALGO_AES_256) {
        recipients.clear();
        FNETestHooks::deliverTEKResponse(harness.traffic, algId, kId);
        if (!recipients.empty()) {
            REQUIRE(function == network::NET_FUNC::KEY_RSP);
            p25::kmm::KMMModifyKey response;
            REQUIRE(payload.size() >= 11U + response.fullLength());
            REQUIRE(response.decode(payload.data() + 11U));
            CHECK(response.getAlgId() == algId);
            auto items = response.getKeysetItem().keys();
            REQUIRE(items.size() == 1U);
            CHECK(items.front().kId() == kId);
        }
        std::sort(recipients.begin(), recipients.end());
        return recipients;
    };

    request(PEER_A, FIRST);
    SECTION("A partial upstream response only satisfies matching requests in a batch") {
        auto packet = FNEHarness::makeTEKBatch(RID, ALG, { SECOND, 13U });
        FNETestHooks::dispatchTraffic(harness.traffic, network::NET_FUNC::MULTI_KEY_REQ,
            network::NET_SUBFUNC::NOP, PEER_B, packet);
        FNETestHooks::deliverTEKResponse(harness.traffic, ALG, SECOND);
        REQUIRE(recipients == std::vector<uint32_t>{ PEER_B });
        REQUIRE(function == network::NET_FUNC::MULTI_KEY_RSP);
        CHECK(network::BaseNetwork::validMultiKeyPacket(function, payload.data(), payload.size()));
        CHECK(respond(13U).empty());
        CHECK(respond(FIRST) == std::vector<uint32_t>{ PEER_A });
    }
    SECTION("Multiple outstanding requests survive out-of-order responses and retries") {
        request(PEER_A, SECOND);
        request(PEER_A, SECOND);
        request(PEER_B, FIRST);
        CHECK(respond(SECOND) == std::vector<uint32_t>{ PEER_A });
        CHECK(respond(SECOND).empty());
        CHECK(respond(FIRST) == std::vector<uint32_t>{ PEER_A, PEER_B });
        CHECK(respond(FIRST).empty());
    }
    SECTION("A different algorithm cannot satisfy the same key ID") {
        CHECK(respond(FIRST, P25DEF::ALGO_AES_128).empty());
        CHECK(respond(FIRST) == std::vector<uint32_t>{ PEER_A });
    }
    SECTION("A new connection cannot inherit another session's pending request") {
        auto retained = FNETestHooks::retainPeer(harness.traffic, PEER_A);
        FNETestHooks::removePeer(harness.traffic, PEER_A);
        FNETestHooks::addPeer(harness.traffic, PEER_A, network::NET_STAT_RUNNING, true);
        CHECK(respond(FIRST).empty());
    }
    SECTION("An unanswered request expires and can be retried") {
        FNETestHooks::expireTEKRequests(harness.traffic);
        CHECK(respond(FIRST).empty());
        request(PEER_A, FIRST);
        CHECK(respond(FIRST) == std::vector<uint32_t>{ PEER_A });
    }
}

TEST_CASE("FNE replicated peer snapshots are stable copies", "[fne][replication]")
{
    FNEHarness harness;
    json::array peers;
    json::object peer;
    uint32_t replicatedPeerId = 2001U;
    peer["peerId"].set<uint32_t>(replicatedPeerId);
    peers.push_back(json::value(peer));

    FNETestHooks::updateReplicatedPeers(harness.traffic, 1001U, peers);
    std::unordered_map<uint32_t, json::array> snapshot = FNETestHooks::replicatedPeersSnapshot(harness.traffic);
    REQUIRE(snapshot.size() == 1U);
    REQUIRE(snapshot.at(1001U).size() == 1U);

    FNETestHooks::eraseReplicatedPeers(harness.traffic, 1001U);
    REQUIRE(FNETestHooks::replicatedPeersSnapshot(harness.traffic).empty());
    REQUIRE(snapshot.at(1001U).size() == 1U);
}

TEST_CASE("FNE traffic dispatcher rejects truncated pre-authentication packets", "[fne][hooks][security]")
{
    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, 1001U, network::NET_STAT_WAITING_AUTHORISATION);

    REQUIRE_NOTHROW(FNETestHooks::dispatchTraffic(harness.traffic, network::NET_FUNC::RPTK,
        network::NET_SUBFUNC::NOP, 1001U, std::vector<uint8_t>(8U)));
    REQUIRE(FNETestHooks::peerState(harness.traffic, 1001U) == network::NET_STAT_WAITING_AUTHORISATION);

    REQUIRE_NOTHROW(FNETestHooks::dispatchTraffic(harness.traffic, network::NET_FUNC::RPTC,
        network::NET_SUBFUNC::NOP, 1001U, std::vector<uint8_t>(8U)));
    REQUIRE(FNETestHooks::peerState(harness.traffic, 1001U) == network::NET_STAT_WAITING_AUTHORISATION);
}

TEST_CASE("FNE metadata dispatcher rejects truncated log transfers", "[fne][hooks][security]")
{
    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, 1001U, network::NET_STAT_RUNNING, true);

    REQUIRE_NOTHROW(FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::TRANSFER, network::NET_SUBFUNC::TRANSFER_SUBFUNC_ACTIVITY,
        1001U, std::vector<uint8_t>(11U)));
    REQUIRE_NOTHROW(FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::TRANSFER, network::NET_SUBFUNC::TRANSFER_SUBFUNC_DIAG,
        1001U, std::vector<uint8_t>(10U)));
    REQUIRE(FNETestHooks::peerState(harness.traffic, 1001U) == network::NET_STAT_RUNNING);
}

namespace {
    /**
     * @brief Builds a network PDU frame carrying one encoded CAI block, as a peer forwards it.
     * @param blocksToFollow Blocks to follow announced by the PDU header.
     * @param currentBlock Index of the carried block (0 is the header block).
     * @param[in] block Encoded CAI block (P25_PDU_FEC_LENGTH_BYTES).
     * @returns std::vector<uint8_t> Network PDU frame.
     */
    std::vector<uint8_t> p25PDUNetworkFrame(uint8_t blocksToFollow, uint8_t currentBlock, const uint8_t* block)
    {
        using namespace p25::defines;

        std::vector<uint8_t> frame(24U + P25_PDU_FEC_LENGTH_BYTES, 0x00U);
        SET_UINT24(P25_PDU_FEC_LENGTH_BYTES, frame.data(), 8U);
        frame[20U] = blocksToFollow;
        frame[21U] = currentBlock;
        frame[22U] = DUID::PDU;
        ::memcpy(frame.data() + 24U, block, P25_PDU_FEC_LENGTH_BYTES);
        return frame;
    }

    /**
     * @brief Encodes an inbound P25 response header block.
     * @param ackClass Response class.
     * @param ackType Response type.
     * @param blocksToFollow Blocks to follow announced by the header.
     * @param[out] block Buffer receiving the encoded header block (P25_PDU_FEC_LENGTH_BYTES).
     */
    void p25ResponseHeader(uint8_t ackClass, uint8_t ackType, uint8_t blocksToFollow, uint8_t* block)
    {
        using namespace p25::defines;

        p25::data::DataHeader header;
        header.setFormat(PDUFormatType::RSP);
        header.setMFId(MFG_STANDARD);
        header.setOutbound(false);
        header.setResponseClass(ackClass);
        header.setResponseType(ackType);
        header.setResponseStatus(3U);
        header.setLLId(9051U);
        header.setBlocksToFollow(blocksToFollow);
        ::memset(block, 0x00U, P25_PDU_FEC_LENGTH_BYTES);
        header.encode(block);
    }
}

TEST_CASE("FNE upstream packet data defaults to enabled and can be toggled",
    "[fne][network][packet-data][upstream]")
{
    network::PeerNetwork upstream("127.0.0.1", 62041U, 0U, 888888U,
        "test-password", true, false, true, true, true, true, true, true,
        true, true, false, false);
    CHECK_FALSE(upstream.isPacketDataDisabled());
    upstream.setDisablePacketData(true);
    CHECK(upstream.isPacketDataDisabled());
    upstream.setDisablePacketData(false);
    CHECK_FALSE(upstream.isPacketDataDisabled());
}

TEST_CASE("FNE packet data receive filtering applies only to the disabled upstream",
    "[fne][network][dmr][p25][packet-data][upstream]")
{
    constexpr uint32_t PEER_ID = 888888U;
    constexpr uint32_t OTHER_PEER_ID = 777777U;
    constexpr uint32_t STREAM_ID = 4242U;
    FNEHarness harness;
    network::PeerNetwork upstream("127.0.0.1", 62041U, 0U, PEER_ID,
        "test-password", true, false, true, true, true, true, true, true,
        true, true, false, false);
    // Keep relay destinations inactive: this test exercises reception without UDP I/O.
    upstream.enable(false);
    FNETestHooks::setUpstreamPeer(harness.host, PEER_ID, &upstream);
    std::shared_ptr<void> cleanup(nullptr, [&](void*) {
        FNETestHooks::setUpstreamPeer(harness.host, PEER_ID, nullptr);
    });

    std::vector<uint8_t> frame;
    bool p25 = false;
    SECTION("DMR valid group response header") {
        frame.resize(55U, 0U);
        SET_UINT24(9051U, frame.data(), 5U);
        SET_UINT24(9052U, frame.data(), 8U);
        frame[15U] = 0x20U | dmr::defines::DataType::DATA_HEADER;
        dmr::data::DataHeader header;
        header.setGI(true);
        header.setDPF(dmr::defines::DPF::RESPONSE);
        header.setSrcId(9051U);
        header.setDstId(9052U);
        header.setBlocksToFollow(0U);
        header.encode(frame.data() + 20U);
    }
    SECTION("P25 valid response header") {
        p25 = true;
        uint8_t block[p25::defines::P25_PDU_FEC_LENGTH_BYTES];
        p25ResponseHeader(p25::defines::PDUAckClass::ACK, p25::defines::PDUAckType::ACK, 0U, block);
        frame = p25PDUNetworkFrame(0U, 0U, block);
    }

    auto receive = [&](uint32_t peerId, bool fromUpstream) {
        if (p25) {
            return harness.traffic.p25TrafficHandler()->packetData()->processFrame(
                frame.data(), uint32_t(frame.size()), peerId, 0U, STREAM_ID, fromUpstream);
        }
        return harness.traffic.dmrTrafficHandler()->packetData()->processFrame(
            frame.data(), uint32_t(frame.size()), peerId, 0U, STREAM_ID, fromUpstream);
    };

    REQUIRE(receive(PEER_ID, true));
    upstream.setDisablePacketData(true);
    CHECK_FALSE(receive(PEER_ID, true));
    CHECK_FALSE(receive(PEER_ID, true));
    CHECK(receive(OTHER_PEER_ID, true));
    CHECK(receive(PEER_ID, false));
    upstream.setDisablePacketData(false);
    CHECK(receive(PEER_ID, true));
}

TEST_CASE("FNE P25 PDU assembly recovers from a response missing its data block",
    "[fne][p25][packet-data][pdu]")
{
    using namespace p25::defines;

    constexpr uint32_t PEER_ID = 71002U;
    constexpr uint32_t STREAM_ID = 4242U;

    FNEHarness harness;
    network::callhandler::packetdata::P25PacketData* packetData = harness.traffic.p25TrafficHandler()->packetData();
    REQUIRE(packetData != nullptr);

    uint8_t sackHeader[P25_PDU_FEC_LENGTH_BYTES];
    p25ResponseHeader(PDUAckClass::ACK_RETRY, PDUAckType::ACK, 1U, sackHeader);
    uint8_t ackHeader[P25_PDU_FEC_LENGTH_BYTES];
    p25ResponseHeader(PDUAckClass::ACK, PDUAckType::ACK, 0U, ackHeader);

    // a peer that forwards only the header of a selective retry response leaves the
    // announced data block outstanding
    std::vector<uint8_t> frame = p25PDUNetworkFrame(1U, 0U, sackHeader);
    REQUIRE(packetData->processFrame(frame.data(), uint32_t(frame.size()), PEER_ID, 0U, STREAM_ID));
    CHECK(FNETestHooks::p25HeldPDUBlocks(harness.traffic, PEER_ID) == 1U);

    // a header announcing more blocks than the receiver supports does not replace the
    // held transaction
    uint8_t longHeader[P25_PDU_FEC_LENGTH_BYTES];
    p25ResponseHeader(PDUAckClass::ACK_RETRY, PDUAckType::ACK, uint8_t(P25_MAX_PDU_BLOCKS), longHeader);
    frame = p25PDUNetworkFrame(uint8_t(P25_MAX_PDU_BLOCKS), 0U, longHeader);
    CHECK_FALSE(packetData->processFrame(frame.data(), uint32_t(frame.size()), PEER_ID, 0U, STREAM_ID));
    CHECK(FNETestHooks::p25HeldPDUBlocks(harness.traffic, PEER_ID) == 1U);

    // the next header from the same peer opens a new transaction and must be processed,
    // not rejected as a conflicting duplicate of the stale header
    frame = p25PDUNetworkFrame(0U, 0U, ackHeader);
    CHECK(packetData->processFrame(frame.data(), uint32_t(frame.size()), PEER_ID, 0U, STREAM_ID));
    CHECK(FNETestHooks::p25HeldPDUBlocks(harness.traffic, PEER_ID) == 0U);

    // a complete selective retry response (header and its data block) leaves no state behind
    uint8_t retryBlock[P25_PDU_FEC_LENGTH_BYTES];
    ::memset(retryBlock, 0x00U, P25_PDU_FEC_LENGTH_BYTES);
    frame = p25PDUNetworkFrame(1U, 0U, sackHeader);
    REQUIRE(packetData->processFrame(frame.data(), uint32_t(frame.size()), PEER_ID, 0U, STREAM_ID));
    frame = p25PDUNetworkFrame(1U, 1U, retryBlock);
    REQUIRE(packetData->processFrame(frame.data(), uint32_t(frame.size()), PEER_ID, 0U, STREAM_ID));
    CHECK(FNETestHooks::p25HeldPDUBlocks(harness.traffic, PEER_ID) == 0U);

    // a data block that arrives ahead of its own header is kept, and the transaction
    // completes when the header follows
    frame = p25PDUNetworkFrame(1U, 1U, retryBlock);
    REQUIRE(packetData->processFrame(frame.data(), uint32_t(frame.size()), PEER_ID, 0U, STREAM_ID));
    CHECK(FNETestHooks::p25HeldPDUBlocks(harness.traffic, PEER_ID) == 1U);
    frame = p25PDUNetworkFrame(1U, 0U, sackHeader);
    REQUIRE(packetData->processFrame(frame.data(), uint32_t(frame.size()), PEER_ID, 0U, STREAM_ID));
    CHECK(FNETestHooks::p25HeldPDUBlocks(harness.traffic, PEER_ID) == 0U);
}

TEST_CASE("FNE metadata diagnostics honor peer suppression and resume", "[fne][network][peer-diagnostics]")
{
    FNEHarness harness;
    FNETestHooks::addPeer(harness.traffic, 1001U, network::NET_STAT_RUNNING, true);
    FNETestHooks::addPeer(harness.traffic, 1002U, network::NET_STAT_RUNNING, true);
    const std::string message("peer-diagnostic-suppression-test");
    std::vector<uint8_t> frame(network::TRANSFER_PCKT_HDR_LEN + message.size(), 0U);
    ::memcpy(frame.data() + network::TRANSFER_PCKT_HDR_LEN, message.data(), message.size());
    std::ostringstream output;
    const uint32_t previousLevel = g_logDisplayLevel;
    // Restore the process-wide logger even when a REQUIRE aborts the test.
    std::shared_ptr<void> restore(nullptr, [previousLevel](void*) {
        log_internal::SetInternalOutputStream(std::cerr);
        g_logDisplayLevel = previousLevel;
    });
    log_internal::SetInternalOutputStream(output);
    g_logDisplayLevel = 0U;

    FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::TRANSFER, network::NET_SUBFUNC::TRANSFER_SUBFUNC_DIAG, 1001U, frame);
    REQUIRE(output.str().find(message) != std::string::npos);
    output.str("");
    REQUIRE(harness.traffic.peerDiagnosticRules().update(1001U, 1001U, 60U));
    FNETestHooks::removePeer(harness.traffic, 1001U);
    FNETestHooks::addPeer(harness.traffic, 1001U, network::NET_STAT_RUNNING, true);
    FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::TRANSFER, network::NET_SUBFUNC::TRANSFER_SUBFUNC_DIAG, 1001U, frame);
    CHECK(output.str().find(message) == std::string::npos);
    FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::TRANSFER, network::NET_SUBFUNC::TRANSFER_SUBFUNC_DIAG, 1002U, frame);
    CHECK(output.str().find(message) != std::string::npos);
    output.str("");
    REQUIRE(harness.traffic.peerDiagnosticRules().update(1001U, 1001U, 0U));
    FNETestHooks::dispatchMetadata(harness.traffic, harness.metadata,
        network::NET_FUNC::TRANSFER, network::NET_SUBFUNC::TRANSFER_SUBFUNC_DIAG, 1001U, frame);
    CHECK(output.str().find(message) != std::string::npos);
}

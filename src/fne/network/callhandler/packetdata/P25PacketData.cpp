// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Converged FNE Software
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2024-2026 Bryan Biedenkapp, N2PLL
 *
 */
#include "fne/Defines.h"
#include "common/p25/kmm/KMMFactory.h"
#include "common/p25/data/ConventionalRegistration.h"
#include "common/p25/data/IPv4Packet.h"
#include "common/p25/sndcp/SNDCPFactory.h"
#include "common/p25/lc/tsbk/TSBKFactory.h"
#include "common/p25/Sync.h"
#include "common/edac/CRC.h"
#include "common/Clock.h"
#include "common/Log.h"
#include "common/Thread.h"
#include "common/Utils.h"
#include "network/TrafficNetwork.h"
#include "network/P25OTARService.h"
#include "network/callhandler/packetdata/P25PacketData.h"
#include "HostFNE.h"

using namespace system_clock;
using namespace network;
using namespace network::callhandler;
using namespace network::callhandler::packetdata;
using namespace network::callhandler::packetdata::p25data;
using namespace p25;
using namespace p25::defines;
using namespace p25::data;
using namespace p25::kmm;
using namespace p25::sndcp;

#include <algorithm>
#include <cassert>
#include <chrono>
#include <utility>

#if !defined(_WIN32)
#include <netinet/ip.h>
#endif // !defined(_WIN32)

// ---------------------------------------------------------------------------
//  Constants
// ---------------------------------------------------------------------------

const uint8_t DATA_CALL_COLL_TIMEOUT = 60U;
const uint8_t MAX_PKT_RETRY_CNT = 2U;

const uint32_t INTERPACKET_DELAY = 100U; // milliseconds
const uint32_t ARP_RETRY_MS = 5000U; // milliseconds
const uint32_t SUBSCRIBER_READY_RETRY_MS = 1000U; // milliseconds
const uint32_t CONVENTIONAL_LOCATION_MAX_AGE_MS = 300000U; // 5 minutes

// trunked (SNDCP) downlink paging; kept shorter than the 10 second Ready Timer in the
// context accept, after which the SU returns to the control channel
const uint32_t SNDCP_ON_CHANNEL_MS = 8000U;     // milliseconds an SU is taken to stay on the data channel
const uint32_t SNDCP_PDCH_SETTLE_MS = 1200U;    // milliseconds from a grant to the first outbound PDU
const uint32_t SNDCP_PAGE_RETRY_MS = 4000U;     // milliseconds between data pages (an SU answers in about 3 seconds)
const uint32_t SNDCP_PAGE_HOLD_MS = 200U;       // milliseconds between checks while a page is outstanding
const uint8_t SNDCP_PAGE_MAX = 4U;              // data pages sent before the packet is dropped

// trunked (SNDCP) confirmed downlink retransmission
const uint32_t SNDCP_LLC_ACK_TIMEOUT_MS = 4500U;    // milliseconds to wait for the link-layer ACK (seen up to 3.1 seconds)
const uint8_t SNDCP_LLC_RETX_MAX = 2U;              // retransmissions before the PDU is given up on
const uint32_t SNDCP_LLC_RESEND_STUCK_MS = 30000U;  // milliseconds a queued retransmission may wait to leave

// ---------------------------------------------------------------------------
//  Public Class Members
// ---------------------------------------------------------------------------

/* Initializes a new instance of the P25PacketData class. */

P25PacketData::P25PacketData(TrafficNetwork* network, TagP25Data* tag, bool debug) :
    m_network(network),
    m_tag(tag),
    m_assembler(nullptr),
    m_packetScheduler(network->m_vtunQueueMaxFrames, network->m_vtunQueueMaxBytes),
    m_status(),
    m_neighborCache(),
    m_bindingRegistry(),
    m_locationRegistry(CONVENTIONAL_LOCATION_MAX_AGE_MS),
    m_dataLinkManager(),
    m_conventionalDataService(m_bindingRegistry, m_dataLinkManager,
        ConventionalRegistrationPolicy { false, 0U, [this](uint32_t llId, uint32_t) { return allocateIPAddress(llId); } }),
    m_scepService(m_bindingRegistry),
    m_debug(debug)
{
    assert(network != nullptr);
    assert(tag != nullptr);

    data::Assembler::setVerbose(network->m_verbose);
    data::Assembler::setDumpPDUData(network->m_dumpPacketData);

    m_assembler = new data::Assembler();
    m_assembler->setBlockWriter([](const void* userContext, const uint8_t currentBlock, const uint8_t *data, uint32_t len, bool lastBlock) {
        UserContext* context = const_cast<UserContext*>(static_cast<const UserContext*>(userContext));
        if (context == nullptr) {
            return;
        }

        P25PacketData* packetData = static_cast<P25PacketData*>(context->obj);
        if (packetData == nullptr) {
            return;
        }

        if (!packetData->writeNetwork(context->peerId, context->srcPeerId, context->peerNet, *(context->header),
            currentBlock, data, len, context->pktSeq, context->streamId))
            context->success = false;
    });
}

/* Finalizes a instance of the P25PacketData class. */

P25PacketData::~P25PacketData()
{
    if (m_assembler != nullptr)
        delete m_assembler;
}

/* Process a data frame from the network. */

bool P25PacketData::processFrame(const uint8_t* data, uint32_t len, uint32_t peerId, uint16_t pktSeq, uint32_t streamId, bool fromUpstream)
{
    // validate the incoming network data frame
    if (data == nullptr || len < 24U) {
        LogError(LOG_P25, P25_PDU_STR ", truncated network PDU header, len = %u", len);
        return false;
    }

    hrc::hrc_t pktTime = hrc::now();

    uint8_t totalBlocks = data[20U] + 1U;
    uint32_t blockLength = GET_UINT24(data, 8U);
    uint8_t currentBlock = data[21U];

    if (totalBlocks == 0U)
        return false;
    if (blockLength == 0U)
        return false;

    // check if packet data is disabled for upstream peers
    if (fromUpstream) {
        if (m_network->m_host->m_peerNetworks.find(peerId) != m_network->m_host->m_peerNetworks.end() &&
            m_network->m_host->m_peerNetworks[peerId]->isPacketDataDisabled()) {
            return false;
        }
    }

    auto it = std::find_if(m_status.begin(), m_status.end(), [&](StatusMapPair x) { return x.second->peerId == peerId; });
    if (it == m_status.end()) {
        // create a new status entry
        m_status.lock(true);
        RxStatus* status = new RxStatus();
        status->callStartTime = pktTime;
        status->streamId = streamId;
        status->peerId = peerId;
        status->totalBlocks = totalBlocks;
        m_status.unlock();

        m_status.insert(peerId, status);
    }

    RxStatus* status = m_status[peerId];
    if ((status->streamId != 0U && streamId != status->streamId) || status->callBusy) {
        LogDebugEx(LOG_NET, "P25PacketData::processFrame()", "streamId = %u, status->streamId = %u, status->callBusy = %u", streamId, status->streamId, status->callBusy);
        if (m_network->m_callCollisionTimeout > 0U) {
            uint64_t lastPktDuration = hrc::diff(hrc::now(), status->lastPacket);
            if ((lastPktDuration / 1000) > m_network->m_callCollisionTimeout) {
                LogWarning((fromUpstream) ? LOG_PEER : LOG_MASTER, "P25, Data Call Collision, lasted more then %us with no further updates, resetting call source", m_network->m_callCollisionTimeout);

                m_status.lock(false);
                status->streamId = streamId;
                status->callBusy = false;
                m_status.unlock();
            }
            else {
                LogWarning((fromUpstream) ? LOG_PEER : LOG_MASTER, "P25, Data Call Collision, peer = %u, streamId = %u, rxPeer = %u, rxStreamId = %u, fromUpstream = %u",
                    peerId, streamId, status->peerId, status->streamId, fromUpstream);
                return false;
            }
        } else {
            m_status.lock(false);
            status->streamId = streamId;
            m_status.unlock();
        }
    }

    if (status->callBusy) {
        LogWarning((fromUpstream) ? LOG_PEER : LOG_MASTER, "P25, Data Call Lockout, cannot process data packets while data call in progress, peer = %u, streamId = %u, fromUpstream = %u",
            peerId, streamId, fromUpstream);
        return false;
    }

    m_status.lock(false);
    status->lastPacket = hrc::now();
    m_status.unlock();

    // network PDU messages always carry one 25-byte encoded CAI block after
    // their 24-byte metadata header -- reject inconsistent framing before copy
    if (blockLength != P25_PDU_FEC_LENGTH_BYTES || len < (24U + blockLength) ||
        totalBlocks == 0U || currentBlock >= totalBlocks ||
        currentBlock >= P25_MAX_PDU_BLOCKS || status->totalBlocks > P25_MAX_PDU_BLOCKS) {
        LogError(LOG_P25, P25_PDU_STR ", too many PDU blocks to process, %u > %u", currentBlock, P25_MAX_PDU_BLOCKS);
        return false;
    }

    LogInfoEx(LOG_NET, P25_PDU_STR ", received block %u, peerId = %u, len = %u",
        currentBlock, peerId, blockLength);

    // a header block that differs from the header already held for this peer opens a new PDU
    // transaction; the held transaction (e.g. a response header whose announced data block never
    // arrived) can never complete, and keeping it would reject every later header from the peer
    // as a conflicting duplicate, so discard it and start over with this header; data blocks held
    // without a header are kept, they may simply have arrived ahead of this header
    if (currentBlock == 0U && totalBlocks <= P25_MAX_PDU_BLOCKS) {
        auto heldHeader = status->receivedBlocks.find(0U);
        if (heldHeader != status->receivedBlocks.end() &&
            ::memcmp(heldHeader->second, data + 24U, blockLength) != 0) {
            LogWarning(LOG_P25, P25_PDU_STR ", discarding incomplete PDU, peer = %u, streamId = %u, blocks = %u of %u",
                peerId, status->streamId, status->dataBlockCnt, status->totalBlocks);

            m_status.erase(peerId);
            delete status;

            m_status.lock(true);
            status = new RxStatus();
            status->callStartTime = pktTime;
            status->lastPacket = pktTime;
            status->streamId = streamId;
            status->peerId = peerId;
            status->totalBlocks = totalBlocks;
            m_status.unlock();

            m_status.insert(peerId, status);
        }
    }

    // store the received block
    auto existing = status->receivedBlocks.find(currentBlock);
    if (existing != status->receivedBlocks.end()) {
        if (::memcmp(existing->second, data + 24U, blockLength) != 0) {
            LogWarning(LOG_P25, P25_PDU_STR ", conflicting duplicate block %u", currentBlock);
            return false;
        } else {
            LogWarning(LOG_P25, P25_PDU_STR ", ignoring identical duplicate block %u", currentBlock);
        }
    }

    uint8_t* blockData = new uint8_t[blockLength];
    ::memcpy(blockData, data + 24U, blockLength);
    status->receivedBlocks.emplace(currentBlock, blockData);
    status->dataBlockCnt = (uint16_t)status->receivedBlocks.size();

    totalBlocks = status->totalBlocks;
    if (status->dataBlockCnt == totalBlocks) {
        for (uint16_t i = 0U; i < totalBlocks; i++) {
            if (status->receivedBlocks.find(i) != status->receivedBlocks.end()) {
                // block 0 is always the PDU header block
                if (i == 0U) {
                    bool ret = status->assembler.disassemble(status->receivedBlocks[i], P25_PDU_FEC_LENGTH_BYTES, true);
                    if (!ret) {
                        status->streamId = 0U;
                        status->clearReceivedBlocks();
                        return false;
                    }

                    LogInfoEx(LOG_P25, P25_PDU_STR ", peerId = %u, ack = %u, outbound = %u, fmt = $%02X, sap = $%02X, fullMessage = %u, blocksToFollow = %u, padLength = %u, packetLength = %u, S = %u, n = %u, seqNo = %u, hdrOffset = %u, llId = %u",
                        peerId, status->assembler.dataHeader.getAckNeeded(), status->assembler.dataHeader.getOutbound(), status->assembler.dataHeader.getFormat(), status->assembler.dataHeader.getSAP(), status->assembler.dataHeader.getFullMessage(),
                        status->assembler.dataHeader.getBlocksToFollow(), status->assembler.dataHeader.getPadLength(), status->assembler.dataHeader.getPacketLength(), status->assembler.dataHeader.getSynchronize(), status->assembler.dataHeader.getNs(), 
                        status->assembler.dataHeader.getFSN(), status->assembler.dataHeader.getHeaderOffset(), status->assembler.dataHeader.getLLId());

                    // make sure we don't get a PDU with more blocks then we support
                    if (status->assembler.dataHeader.getBlocksToFollow() >= P25_MAX_PDU_BLOCKS) {
                        LogError(LOG_P25, P25_PDU_STR ", too many PDU blocks to process, %u > %u", status->assembler.dataHeader.getBlocksToFollow(), P25_MAX_PDU_BLOCKS);
                        status->streamId = 0U;
                        status->clearReceivedBlocks();
                        return false;
                    }

                    status->hasRxHeader = true;
                    status->llId = status->assembler.dataHeader.getLLId();

                    m_dataLinkManager.setReady(status->llId, true);

                    // is this a response header?
                    if (status->assembler.dataHeader.getFormat() == PDUFormatType::RSP) {
                        dispatch(peerId);

                        // A response PDU is a complete one-block transaction.
                        // Do not retain an RxStatus with totalBlocks reset to
                        // zero: the next PDU from this peer would reuse it and
                        // could never satisfy dataBlockCnt == totalBlocks.
                        m_status.erase(peerId);
                        delete status;
                        status = nullptr;
                        return true;
                    }

                    LogInfoEx((fromUpstream) ? LOG_PEER : LOG_MASTER, "P25, Data Call Start, peer = %u, llId = %u, streamId = %u, fromUpstream = %u", peerId, status->llId, streamId, fromUpstream);
                    continue;
                }

                status->callBusy = true;
                bool ret = status->assembler.disassemble(status->receivedBlocks[i], blockLength);
                if (!ret) {
                    status->callBusy = false;
                    status->clearReceivedBlocks();
                    return false;
                }
                else {
                    if (status->hasRxHeader && status->assembler.getComplete()) {
                        // is the source ID a blacklisted ID?
                        lookups::RadioId rid = m_network->m_ridLookup->find(status->assembler.dataHeader.getLLId());
                        if (!rid.radioDefault()) {
                            if (!rid.radioEnabled()) {
                                // report error event to metrics
                                TrafficNetwork::MetricsLogging::logCallErrorEvent(m_network, peerId, streamId, status->assembler.dataHeader.getLLId(), status->assembler.dataHeader.getLLId(), std::string(DB_ERRSTR_DISABLED_SRC_RID));

                                m_status.erase(peerId);
                                delete status;
                                status = nullptr;
                                return false;
                            }
                        }

                        status->callBusy = true;

                        // process all blocks in the data stream
                        status->pduUserDataLength = status->assembler.getUserDataLength();
                        status->pduUserData = new uint8_t[P25_MAX_PDU_BLOCKS * P25_PDU_CONFIRMED_LENGTH_BYTES + 2U];
                        ::memset(status->pduUserData, 0x00U, P25_MAX_PDU_BLOCKS * P25_PDU_CONFIRMED_LENGTH_BYTES + 2U);

                        // dispatch the PDU data
                        if (status->assembler.getUserData(status->pduUserData) > 0U) {
                            if (m_network->m_dumpPacketData) {
                                Utils::dump(1U, "P25, PDU Packet", status->pduUserData, status->pduUserDataLength);
                            }
                            dispatch(peerId);
                        }

                        uint64_t duration = hrc::diff(pktTime, status->callStartTime);
                        uint32_t srcId = (status->assembler.getExtendedAddress()) ? status->assembler.dataHeader.getSrcLLId() : status->assembler.dataHeader.getLLId();
                        uint32_t dstId = status->assembler.dataHeader.getLLId();
                        LogInfoEx((fromUpstream) ? LOG_PEER : LOG_MASTER, "P25, Data Call End, peer = %u, srcId = %u, dstId = %u, blocks = %u, duration = %u, streamId = %u, fromUpstream = %u",
                            peerId, srcId, dstId, status->assembler.dataHeader.getBlocksToFollow(), duration / 1000, streamId, fromUpstream);

                        TrafficNetwork::MetricsLogging::incrementCallsProcessed(m_network);

                        // report call event to metrics
                        TrafficNetwork::MetricsLogging::logCallEvent(m_network, "P25", peerId, streamId, srcId, dstId, duration);

                        m_status.erase(peerId);
                        delete status;
                        status = nullptr;
                        break;
                    } else {
                        status->callBusy = false;
                    }
                }
            }
        }
    }

    return true;
}

/* Process a data frame from the virtual IP network. */

void P25PacketData::processPacketFrame(const uint8_t* data, uint32_t len, bool alreadyQueued)
{
    uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();

#if !defined(_WIN32)
    IPDecodeResult decoded = m_scepService.decode(data, len);
    if (decoded.result != ConvergenceResult::OK) {
        LogError(LOG_P25, "VTUN SCEP packet rejected, length = %u, reason = %u",
            len, uint8_t(decoded.result));
        return;
    }
    const IPv4Packet& ipPacket = decoded.packet;

    uint32_t networkSrcAddr = htonl(ipPacket.sourceAddress);
    uint32_t networkDstAddr = htonl(ipPacket.destinationAddress);

    char srcIp[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &networkSrcAddr, srcIp, INET_ADDRSTRLEN);

    char dstIp[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &networkDstAddr, dstIp, INET_ADDRSTRLEN);

    uint8_t proto = ipPacket.protocol;
    uint16_t pktLen = ipPacket.totalLength;

#if DEBUG_P25_PDU_DATA
    Utils::dump(1U, "P25, P25PacketData::processPacketFrame() packet", data, pktLen);
#endif

    // lazily materialize provisioned static SCEP bindings before routing
    getLLIdAddress(ipPacket.destinationAddress);
    IPEncodeResult route = m_scepService.encode(data, len);
    if (route.result != ConvergenceResult::OK) {
        LogWarning(LOG_P25, "VTUN SCEP route rejected, dstIp = %s, reason = %u",
            __IP_FROM_UINT(ipPacket.destinationAddress).c_str(), uint8_t(route.result));
        return;
    }
    uint32_t llId = route.llId;

    uint32_t srcProtoAddr = ipPacket.sourceAddress;
    uint32_t tgtProtoAddr = ipPacket.destinationAddress;

    std::string srcIpStr = __IP_FROM_UINT(srcProtoAddr);
    std::string tgtIpStr = __IP_FROM_UINT(tgtProtoAddr);

    LogInfoEx(LOG_P25, "VTUN -> PDU IP Data, srcIp = %s (%u), dstIp = %s (%u), pktLen = %u, proto = %02X%s, llId = %u%s", 
        srcIpStr.c_str(), WUID_FNE, tgtIpStr.c_str(), llId, pktLen, proto, (proto == 0x01) ? " (ICMP)" : "",
        llId, (llId == 0U) ? " (UNRESOLVED - will retry with ARP)" : "");

    // assemble a P25 PDU frame header for transport...
    // a subscriber with an active SNDCP context is sent SN-Data: user data SAP, confirmed,
    // and a 2-octet SNDCP header (PDU type | NSAPI, PCOMP | DCOMP) ahead of the IPv4 datagram
    bool sndcp = false;
    uint8_t nsapi = 0U;
    {
        std::lock_guard<std::mutex> guard(m_sndcpContextLock);
        auto ctx = m_sndcpContexts.find(llId);
        if (ctx != m_sndcpContexts.end() && ctx->second.active) {
            sndcp = true;
            nsapi = ctx->second.nsapi;
        }
    }
    const uint32_t sndcpHdrLen = sndcp ? 2U : 0U;

    data::DataHeader pktHeader;
    bool confirmed = sndcp || route.delivery == DataDeliveryMode::CONFIRMED;
    pktHeader.setFormat(confirmed ? PDUFormatType::CONFIRMED : PDUFormatType::UNCONFIRMED);
    pktHeader.setMFId(MFG_STANDARD);
    pktHeader.setAckNeeded(confirmed);
    pktHeader.setOutbound(true);
    pktHeader.setSAP(sndcp ? PDUSAP::USER_DATA : PDUSAP::PACKET_DATA);
    pktHeader.setHeaderOffset((uint8_t)sndcpHdrLen);
    pktHeader.setLLId(llId);
    pktHeader.setBlocksToFollow(1U);

    pktHeader.calculateLength(pktLen + sndcpHdrLen);
    uint32_t pduLength = pktHeader.getPDULength();
    if (pduLength < pktLen + sndcpHdrLen) {
        LogWarning(LOG_P25, "VTUN, data truncated!");
        pktLen = pduLength - sndcpHdrLen; // don't overflow the buffer
    }

    DECLARE_UINT8_ARRAY(pduUserData, pduLength);
    if (sndcp) {
        pduUserData[0U] = (uint8_t)((SNDCP_PDUType::RF_CONFIRMED << 4) | (nsapi & 0x0FU));
        pduUserData[1U] = 0x00U; // no header or data compression

        LogInfoEx(LOG_P25, "VTUN -> PDU SNDCP user data, llId = %u, nsapi = %u, length = %u", llId, nsapi, pktLen);
    }
    ::memcpy(pduUserData + sndcpHdrLen, data, pktLen);
//#if DEBUG_P25_PDU_DATA
    Utils::dump(1U, "P25, P25PacketData::processPacketFrame(), pduUserData", pduUserData, pduLength);
//#endif

    ScheduledP25DataPacket packet;
    packet.header = pktHeader;
    packet.llId = llId;
    packet.targetIPAddress = tgtProtoAddr;
    packet.dueAt = now + INTERPACKET_DELAY;
    packet.userData.assign(pduUserData, pduUserData + pduLength);

    uint32_t droppedFrames = m_packetScheduler.enqueue(std::move(packet));
    if (droppedFrames > 0U) {
        LogWarning(LOG_P25, "VTUN queue cap reached, dropped %u frame(s), queuedFrames = %u, queuedBytes = %u",
            droppedFrames, uint32_t(m_packetScheduler.size()), m_packetScheduler.byteCount());
    }
#endif // !defined(_WIN32)
}

/* Helper to write a PDU acknowledge response. */

void P25PacketData::write_PDU_Ack_Response(uint8_t ackClass, uint8_t ackType, uint8_t ackStatus, uint32_t llId, bool extendedAddress, uint32_t srcLlId)
{
    if (ackClass == PDUAckClass::ACK && ackType != PDUAckType::ACK)
        return;

    data::DataHeader rspHeader = data::DataHeader();
    rspHeader.setFormat(PDUFormatType::RSP);
    rspHeader.setMFId(MFG_STANDARD);
    rspHeader.setOutbound(true);
    rspHeader.setResponseClass(ackClass);
    rspHeader.setResponseType(ackType);
    rspHeader.setResponseStatus(ackStatus);
    rspHeader.setLLId(llId);
    if (srcLlId > 0U) {
        rspHeader.setSrcLLId(srcLlId);
    }

    if (!extendedAddress)
        rspHeader.setFullMessage(true);
    else
        rspHeader.setFullMessage(false);

    rspHeader.setBlocksToFollow(0U);

    dispatchUserFrameToFNE(rspHeader, srcLlId > 0U, false, nullptr);
}

/* Helper used to return a KMM to the calling SU. */

bool P25PacketData::write_PDU_KMM(const uint8_t* data, uint32_t len, uint32_t llId, bool encrypted, uint8_t algId, uint16_t kId, const uint8_t* mi)
{
    // assemble a P25 PDU frame header for transport...
    data::DataHeader dataHeader = data::DataHeader();
    dataHeader.setFormat(PDUFormatType::CONFIRMED);
    dataHeader.setMFId(MFG_STANDARD);
    dataHeader.setAckNeeded(true);
    dataHeader.setOutbound(true);
    dataHeader.setSAP((encrypted) ? PDUSAP::ENC_USER_DATA : PDUSAP::UNENC_KMM);
    dataHeader.setLLId(llId);
    dataHeader.setBlocksToFollow(1U);

    bool auxiliaryES = false;
    if (encrypted) {
        if (mi == nullptr) {
            LogError(LOG_P25, P25_PDU_STR ", missing MI for encrypted KMM, llId = %u", llId);
            return false;
        }

        dataHeader.setEXSAP(PDUSAP::UNENC_KMM);
        dataHeader.setAlgId(algId);
        dataHeader.setKId(kId);
        dataHeader.setMI(mi);
        auxiliaryES = true;
    }

    dataHeader.calculateLength(len);
    uint32_t pduLength = dataHeader.getPDULength();

    DECLARE_UINT8_ARRAY(pduUserData, pduLength);
    ::memcpy(pduUserData, data, len);

    return dispatchUserFrameToFNE(dataHeader, false, auxiliaryES, pduUserData);
}

/* Updates the timer by the passed number of milliseconds. */

void P25PacketData::clock(uint32_t ms)
{
#if !defined(_WIN32)
    uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    m_conventionalDataService.expire(now);
    m_locationRegistry.expire(now);

    // retransmit trunked downlinks the SU has not acknowledged (this may queue a packet)
    processSNDCPRetransmit(now);

    if (m_packetScheduler.empty()) {
        return;
    }

    ScheduledP25DataPacket* packet = m_packetScheduler.front();
    if (packet == nullptr || now <= packet->dueAt)
        return;

    std::string targetIP = __IP_FROM_UINT(packet->targetIPAddress);
    const uint32_t ipOffset = packet->header.getHeaderOffset(); // SNDCP header, if any
    uint8_t protocol = packet->userData.size() >= ipOffset + 20U ? packet->userData[ipOffset + 9U] : 0U;

    // is this a queued retransmission, or a packet waiting behind a downlink still awaiting its ACK?
    bool retx = false;
    {
        bool pending = false;
        {
            std::lock_guard<std::mutex> guard(m_sndcpPendingLock);
            auto it = m_sndcpPending.find(packet->llId);
            if (it != m_sndcpPending.end()) {
                pending = true;
                retx = packet->retransmit && it->second.resendDue &&
                    it->second.ns == packet->header.getNs() && it->second.userData == packet->userData;
            }
        }

        if (packet->retransmit && !retx) {
            // the ACK arrived (or the record was given up on) while the copy was queued
            LogInfoEx(LOG_P25, P25_PDU_STR ", SNDCP downlink retransmit no longer needed, llId = %u", packet->llId);
            m_packetScheduler.pop();
            return;
        }
        if (pending && !retx) {
            // not counted as a retry: the pending record bounds the wait
            packet->dueAt = now + SUBSCRIBER_READY_RETRY_MS;
            m_packetScheduler.rotate();
            return;
        }
    }

    // gives up on a queued retransmission that cannot be sent
    auto abandonRetx = [&]() {
        clearSNDCPPendingAck(packet->llId);
        m_dataLinkManager.setReady(packet->llId, true);
    };

    if (!retx && packet->retryCount >= (packet->extendedRetry ? MAX_PKT_RETRY_CNT * 2U : MAX_PKT_RETRY_CNT)) {
        LogWarning(LOG_P25, P25_PDU_STR ", max packet retry count exceeded, dropping packet, dstIp = %s",
            targetIP.c_str());
        m_dataLinkManager.setReady(packet->llId, true);
        m_packetScheduler.pop();
        return;
    }

    // trunked (SNDCP) downlink: an SU that has left the data channel is paged on the
    // control channel, and the PDU is held until the site reports the grant
    if (packet->llId != WUID_ALL && packet->header.getSAP() == PDUSAP::USER_DATA &&
        packet->header.getHeaderOffset() == 2U) {
        bool drop = false, noControlCh = false, page = false;
        uint32_t ccPeerId = 0U, vcPeerId = 0U;
        uint8_t nsapi = 0U, pageCount = 0U;
        uint64_t holdUntil = 0U;
        {
            std::lock_guard<std::mutex> guard(m_sndcpContextLock);
            auto it = m_sndcpContexts.find(packet->llId);
            if (it != m_sndcpContexts.end()) {
                SNDCPContext& ctx = it->second;
                ccPeerId = ctx.ccPeerId;
                vcPeerId = ctx.vcPeerId;
                nsapi = ctx.nsapi;
                if (now >= ctx.onChannelUntil) {
                    if (ctx.ccPeerId == 0U) {
                        // no control channel has reported a grant for this SU, so it cannot be paged
                        drop = true;
                        noControlCh = true;
                    } else if (now >= ctx.nextPageAt) {
                        if (ctx.pageCount >= SNDCP_PAGE_MAX) {
                            drop = true;
                            ctx.pageCount = 0U;
                            ctx.nextPageAt = 0U;
                        } else {
                            page = true;
                            ctx.pageCount++;
                            ctx.nextPageAt = now + SNDCP_PAGE_RETRY_MS;
                        }
                    }
                    pageCount = ctx.pageCount;
                    holdUntil = now + SNDCP_PAGE_HOLD_MS;
                } else if (now < ctx.grantedAt + SNDCP_PDCH_SETTLE_MS) {
                    holdUntil = ctx.grantedAt + SNDCP_PDCH_SETTLE_MS; // let the SU arrive on the data channel
                }
            }
        }

        if (drop) {
            if (noControlCh) {
                LogWarning(LOG_P25, P25_PDU_STR ", SNDCP SU is off the data channel and no control channel is known to page it, dropping packet, dstIp = %s (%u)",
                    targetIP.c_str(), packet->llId);
            } else {
                LogWarning(LOG_P25, P25_PDU_STR ", SNDCP data page unanswered, dropping packet, dstIp = %s (%u)",
                    targetIP.c_str(), packet->llId);
            }
            if (retx)
                abandonRetx();
            m_packetScheduler.pop();
            return;
        }

        if (page) {
            std::unique_ptr<lc::tsbk::OSP_SNDCP_DATA_PAGE_REQ> osp = std::make_unique<lc::tsbk::OSP_SNDCP_DATA_PAGE_REQ>();
            osp->setMFId(MFG_STANDARD);
            osp->setSrcId(WUID_FNE);
            osp->setDstId(packet->llId);
            osp->setDataServiceOptions(nsapi & 0x0FU);
            m_tag->write_TSDU(ccPeerId, osp.get());

            LogInfoEx(LOG_P25, P25_PDU_STR ", SNDCP data page, llId = %u, nsapi = %u, peer = %u, attempt = %u",
                packet->llId, nsapi, ccPeerId, pageCount);
        }

        if (holdUntil != 0U) {
            packet->dueAt = holdUntil;
            m_packetScheduler.rotate();
            return;
        }

        // the SU may have been idle for longer than a learned location is kept; it
        // is still reached through the data channel peer it was last heard on
        if (vcPeerId != 0U) {
            ConventionalLocation location;
            location.peerId = vcPeerId;
            location.lastSeen = now;
            m_locationRegistry.updateConventional(packet->llId, location);
        }
    }

    if (packet->llId != WUID_ALL) {
        DataRoute route = m_locationRegistry.resolve(packet->llId, AccessMode::CONVENTIONAL, now);
        if (!route.valid) {
            LogWarning(LOG_P25, P25_PDU_STR ", subscriber location unknown, dstIp = %s (%u)",
                targetIP.c_str(), packet->llId);

            if (retx) {
                abandonRetx();
                m_packetScheduler.pop();
                return;
            }

            UnknownLocationPolicy policy = m_locationRegistry.unknownLocationPolicy();
            if (policy == UnknownLocationPolicy::DROP) {
                m_packetScheduler.pop();
                return;
            }
            if (policy == UnknownLocationPolicy::ARP)
                write_PDU_ARP(packet->targetIPAddress);

            packet->dueAt = now + ARP_RETRY_MS;
            packet->retryCount++;
            m_packetScheduler.rotate();
            return;
        }
    }

    if (!retx && m_dataLinkManager.hasState(packet->llId) &&
        !m_dataLinkManager.isReady(packet->llId)) {
        LogWarning(LOG_P25, P25_PDU_STR ", subscriber not ready, dstIp = %s (%u), proto = %02X%s, will retry in %ums",
            targetIP.c_str(), packet->llId, protocol, (protocol == 0x01U) ? " (ICMP)" : "",
            SUBSCRIBER_READY_RETRY_MS);
        packet->dueAt = now + SUBSCRIBER_READY_RETRY_MS;
        packet->extendedRetry = true;
        packet->retryCount++;
        m_packetScheduler.rotate();
        return;
    }

    LogInfoEx(LOG_P25, "VTUN -> PDU IP Data (queued), dstIp = %s (%u), userDataLen = %u, proto = %02X%s, retries = %u",
        targetIP.c_str(), packet->llId, uint32_t(packet->userData.size()), protocol,
        (protocol == 0x01U) ? " (ICMP)" : "", packet->retryCount);

    const bool confirmed = packet->header.getFormat() == PDUFormatType::CONFIRMED;
    if (confirmed)
        m_dataLinkManager.setReady(packet->llId, false);

    // a retransmission keeps the N(S) its header was first sent with
    if (dispatchUserFrameToFNE(packet->header, false, false, packet->userData.data(), retx)) {
        if (retx) {
            std::lock_guard<std::mutex> guard(m_sndcpPendingLock);
            auto it = m_sndcpPending.find(packet->llId);
            if (it != m_sndcpPending.end()) {
                it->second.sentAt = now;
                it->second.resendDue = false;
            }
        } else if (confirmed && packet->llId != WUID_ALL && packet->header.getSAP() == PDUSAP::USER_DATA &&
            packet->header.getHeaderOffset() == 2U) {
            // remember the PDU until the SU's link-layer ACK arrives
            SNDCPPendingAck pending;
            pending.header = packet->header; // carries the N(S) it was sent with
            pending.userData = packet->userData;
            pending.targetIPAddress = packet->targetIPAddress;
            pending.ns = packet->header.getNs();
            pending.sentAt = now;

            bool replaced = false;
            {
                std::lock_guard<std::mutex> guard(m_sndcpPendingLock);
                replaced = m_sndcpPending.find(packet->llId) != m_sndcpPending.end();
                m_sndcpPending[packet->llId] = pending;
            }
            if (replaced) {
                LogWarning(LOG_P25, P25_PDU_STR ", SNDCP downlink still unacknowledged, replacing pending record, llId = %u, n = %u",
                    packet->llId, uint32_t(pending.ns));
            }
        }

        m_packetScheduler.pop();
    }
    else {
        if (retx) {
            LogWarning(LOG_P25, P25_PDU_STR ", SNDCP downlink retransmit rejected, dropping, llId = %u, n = %u",
                packet->llId, uint32_t(packet->header.getNs()));
            abandonRetx();
            m_packetScheduler.pop();
            return;
        }

        if (confirmed)
            m_dataLinkManager.setReady(packet->llId, true);

        packet->dueAt = now + SUBSCRIBER_READY_RETRY_MS;
        packet->retryCount++;
        m_packetScheduler.rotate();

        LogWarning(LOG_P25, P25_PDU_STR ", downlink dispatch rejected, dstIp = %s (%u), retry = %u",
            targetIP.c_str(), packet->llId, packet->retryCount);
    }
#endif // !defined(_WIN32)
}

/* Process a SNDCP data channel grant relayed by a site's control channel. */

void P25PacketData::processSNDCPChannelGrant(uint32_t peerId, uint32_t llId)
{
    if (llId == 0U || llId == WUID_ALL)
        return;

    uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    {
        std::lock_guard<std::mutex> guard(m_sndcpContextLock);
        SNDCPContext& ctx = m_sndcpContexts[llId];
        ctx.ccPeerId = peerId;
        ctx.grantedAt = now;
        ctx.onChannelUntil = now + SNDCP_ON_CHANNEL_MS;
        ctx.pageCount = 0U;
        ctx.nextPageAt = 0U;
    }

    LogInfoEx(LOG_P25, P25_PDU_STR ", SNDCP data channel grant, llId = %u, peer = %u", llId, peerId);
}

/* Helper to cleanup any call's left in a dangling state without any further updates. */

void P25PacketData::cleanupStale()
{
    // check to see if any peers have been quiet (no ping) longer than allowed
    std::vector<uint32_t> peersToRemove = std::vector<uint32_t>();
    m_status.lock(false);
    for (auto peerStatus : m_status) {
        uint32_t id = peerStatus.first;
        RxStatus* status = peerStatus.second;
        if (status != nullptr) {
            uint64_t lastPktDuration = hrc::diff(hrc::now(), status->lastPacket);
            if ((lastPktDuration / 1000) > 10U) {
                LogWarning(LOG_P25, "P25, Data Call Timeout, lasted more then %us with no further updates", 10U);
                status->callBusy = true; // force flag the call busy
                peersToRemove.push_back(id);
            }
        }
    }
    m_status.unlock();

    // remove any peers
    for (uint32_t peerId : peersToRemove) {
        RxStatus* status = m_status[peerId];
        if (status != nullptr) {
            m_status.erase(peerId);
            delete status;
            status = nullptr;
        }
    }

    // forget downlinks pending an ACK from an SU that no longer has an SNDCP context
    std::vector<uint32_t> pendingLlIds;
    {
        std::lock_guard<std::mutex> guard(m_sndcpPendingLock);
        for (const auto& pending : m_sndcpPending)
            pendingLlIds.push_back(pending.first);
    }
    for (uint32_t llId : pendingLlIds) {
        bool active = false;
        {
            std::lock_guard<std::mutex> guard(m_sndcpContextLock);
            auto ctx = m_sndcpContexts.find(llId);
            active = ctx != m_sndcpContexts.end() && ctx->second.active;
        }
        if (!active)
            clearSNDCPPendingAck(llId);
    }
}

// ---------------------------------------------------------------------------
//  Private Class Members
// ---------------------------------------------------------------------------

/* Helper to clear the downlink awaiting a link-layer ACK from a subscriber. */

void P25PacketData::clearSNDCPPendingAck(uint32_t llId)
{
    std::lock_guard<std::mutex> guard(m_sndcpPendingLock);
    m_sndcpPending.erase(llId);
}

/* Helper to process a link-layer ACK from a subscriber for a confirmed downlink. */

void P25PacketData::processSNDCPDownlinkAck(uint32_t llId, uint8_t ns)
{
    std::lock_guard<std::mutex> guard(m_sndcpPendingLock);
    auto it = m_sndcpPending.find(llId);
    if (it != m_sndcpPending.end() && it->second.ns == ns)
        m_sndcpPending.erase(it);
}

/* Helper to retransmit, or give up on, downlinks that were not acknowledged. */

void P25PacketData::processSNDCPRetransmit(uint64_t now)
{
#if !defined(_WIN32)
    std::vector<SNDCPRetransmitEvent> events;
    std::vector<ScheduledP25DataPacket> resend;

    {
        std::lock_guard<std::mutex> guard(m_sndcpPendingLock);
        for (auto it = m_sndcpPending.begin(); it != m_sndcpPending.end(); ) {
            SNDCPPendingAck& pending = it->second;

            if (pending.resendDue) {
                // the retransmission is still queued, waiting for the SU to reach a data channel
                if (now >= pending.sentAt + SNDCP_LLC_RESEND_STUCK_MS) {
                    events.push_back({ it->first, pending.ns, pending.retxCount, SNDCPRetransmitResult::NEVER_SENT });
                    it = m_sndcpPending.erase(it);
                } else {
                    ++it;
                }
                continue;
            }

            if (now < pending.sentAt + SNDCP_LLC_ACK_TIMEOUT_MS) {
                ++it;
                continue;
            }

            if (pending.retxCount >= SNDCP_LLC_RETX_MAX) {
                events.push_back({ it->first, pending.ns, pending.retxCount, SNDCPRetransmitResult::UNACKNOWLEDGED });
                it = m_sndcpPending.erase(it);
                continue;
            }

            pending.retxCount++;
            pending.sentAt = now;
            pending.resendDue = true;
            events.push_back({ it->first, pending.ns, pending.retxCount, SNDCPRetransmitResult::QUEUED });

            // queue the copy, so the SU is paged first if it has left the data channel
            ScheduledP25DataPacket packet;
            packet.header = pending.header;
            packet.userData = pending.userData;
            packet.llId = it->first;
            packet.targetIPAddress = pending.targetIPAddress;
            packet.dueAt = 0U;
            packet.retransmit = true;
            resend.push_back(packet);
            ++it;
        }
    }

    for (const SNDCPRetransmitEvent& event : events) {
        switch (event.result) {
        case SNDCPRetransmitResult::QUEUED:
            LogInfoEx(LOG_P25, P25_PDU_STR ", SNDCP downlink retransmit, llId = %u, n = %u, attempt = %u",
                event.llId, uint32_t(event.ns), uint32_t(event.attempt));
            break;
        case SNDCPRetransmitResult::UNACKNOWLEDGED:
            LogWarning(LOG_P25, P25_PDU_STR ", SNDCP downlink unacknowledged, dropping, llId = %u, n = %u",
                event.llId, uint32_t(event.ns));
            m_dataLinkManager.setReady(event.llId, true);
            break;
        case SNDCPRetransmitResult::NEVER_SENT:
            LogWarning(LOG_P25, P25_PDU_STR ", SNDCP downlink retransmit never sent, dropping, llId = %u, n = %u",
                event.llId, uint32_t(event.ns));
            m_dataLinkManager.setReady(event.llId, true);
            break;
        }
    }

    for (ScheduledP25DataPacket& packet : resend)
        m_packetScheduler.enqueue(std::move(packet));
#endif // !defined(_WIN32)
}

/* Helper to refresh SNDCP state when a PDU is received from a subscriber. */

void P25PacketData::touchSNDCPContext(uint32_t llId, uint32_t peerId)
{
    if (llId == 0U || llId == WUID_ALL)
        return;

    uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();

    std::lock_guard<std::mutex> guard(m_sndcpContextLock);
    auto it = m_sndcpContexts.find(llId);
    if (it == m_sndcpContexts.end())
        return; // not an SU with trunked packet data state

    it->second.vcPeerId = peerId;
    it->second.onChannelUntil = now + SNDCP_ON_CHANNEL_MS;
}

/* Helper to dispatch PDU user data. */

void P25PacketData::dispatch(uint32_t peerId)
{
    RxStatus* status = m_status[peerId];

    if (status == nullptr) {
        LogError(LOG_P25, P25_PDU_STR ", illegal PDU packet state, status shouldn't be null");
        return;
    }

    // anything received from an SU shows it is on the data channel right now
    touchSNDCPContext(status->assembler.getExtendedAddress() ? status->assembler.dataHeader.getSrcLLId() :
        status->assembler.dataHeader.getLLId(), peerId);

    if (status->assembler.dataHeader.getFormat() == PDUFormatType::RSP) {
        LogInfoEx(LOG_P25, P25_PDU_STR ", ISP, response, peer = %u, fmt = $%02X, rspClass = $%02X, rspType = $%02X, rspStatus = $%02X, llId = %u, srcLlId = %u",
                peerId, status->assembler.dataHeader.getFormat(), status->assembler.dataHeader.getResponseClass(), status->assembler.dataHeader.getResponseType(), status->assembler.dataHeader.getResponseStatus(),
                status->assembler.dataHeader.getLLId(), status->assembler.dataHeader.getSrcLLId());

        const uint32_t responseLlId = status->assembler.getExtendedAddress() ? status->assembler.dataHeader.getSrcLLId() : status->assembler.dataHeader.getLLId();
        if (responseLlId != 0U)
            m_dataLinkManager.setReady(responseLlId, true);

        if (status->assembler.dataHeader.getResponseClass() == PDUAckClass::ACK && status->assembler.dataHeader.getResponseType() == PDUAckType::ACK) {
            if (responseLlId != 0U)
                processSNDCPDownlinkAck(responseLlId, status->assembler.dataHeader.getResponseStatus());

            LogInfoEx(LOG_P25, P25_PDU_STR ", ISP, response, OSP ACK, peer = %u, llId = %u, all blocks received OK, n = %u",
                peerId, status->assembler.dataHeader.getLLId(), status->assembler.dataHeader.getResponseStatus());
        } else {
            if (status->assembler.dataHeader.getResponseClass() == PDUAckClass::NACK) {
                switch (status->assembler.dataHeader.getResponseType()) {
                    case PDUAckType::NACK_ILLEGAL:
                        LogInfoEx(LOG_P25, P25_PDU_STR ", ISP, response, OSP NACK, illegal format, peer = %u, llId = %u",
                            peerId, status->assembler.dataHeader.getLLId());
                        break;
                    case PDUAckType::NACK_PACKET_CRC:
                        LogInfoEx(LOG_P25, P25_PDU_STR ", ISP, response, OSP NACK, packet CRC error, peer = %u, llId = %u, n = %u",
                            peerId, status->assembler.dataHeader.getLLId(), status->assembler.dataHeader.getResponseStatus());
                        break;
                    case PDUAckType::NACK_SEQ:
                    case PDUAckType::NACK_OUT_OF_SEQ:
                        LogInfoEx(LOG_P25, P25_PDU_STR ", ISP, response, OSP NACK, packet out of sequence, peer = %u, llId = %u, seqNo = %u",
                            peerId, status->assembler.dataHeader.getLLId(), status->assembler.dataHeader.getResponseStatus());
                        break;
                    case PDUAckType::NACK_UNDELIVERABLE:
                        LogInfoEx(LOG_P25, P25_PDU_STR ", ISP, response, OSP NACK, packet undeliverable, peer = %u, llId = %u, n = %u",
                            peerId, status->assembler.dataHeader.getLLId(), status->assembler.dataHeader.getResponseStatus());
                        break;

                    default:
                        break;
                    }
            }
        }

        return;
    }

    // handle unconfirmed PDU format and set the data link manager ready state if necessary
    if (status->assembler.dataHeader.getFormat() == PDUFormatType::UNCONFIRMED) {
        const uint32_t responseLlId = status->assembler.getExtendedAddress() ?
            status->assembler.dataHeader.getSrcLLId() : status->assembler.dataHeader.getLLId();

        if (responseLlId != 0U)
            m_dataLinkManager.setReady(responseLlId, true);
    }

    // do not route or inject incomplete/invalid confirmed payloads -- the empty
    // ACK_RETRY is the interoperable whole-PDU fallback until bitmap-selective
    // retry is implemented; a complete packet with a bad CRC is explicitly NACKed
    if (status->assembler.dataHeader.getFormat() == PDUFormatType::CONFIRMED &&
        (status->assembler.getUndecodableBlockCount() > 0U ||
         status->assembler.getPacketCRCFailed())) {
        const uint32_t srcLlId = status->assembler.getExtendedAddress() ? status->assembler.dataHeader.getSrcLLId() : status->assembler.dataHeader.getLLId();
        const uint32_t dstLlId = status->assembler.dataHeader.getLLId();
        const uint8_t responseClass = status->assembler.getUndecodableBlockCount() > 0U ? PDUAckClass::ACK_RETRY : PDUAckClass::NACK;
        const uint8_t responseType = status->assembler.getUndecodableBlockCount() > 0U ? PDUAckType::ACK : PDUAckType::NACK_PACKET_CRC;

        write_PDU_Ack_Response(responseClass, responseType, status->assembler.dataHeader.getNs(), srcLlId, 
            status->assembler.getExtendedAddress(), dstLlId);
        return;
    }

    uint8_t sap = (status->assembler.getExtendedAddress()) ? status->assembler.dataHeader.getEXSAP() : status->assembler.dataHeader.getSAP();
    if (status->assembler.getAuxiliaryES())
        sap = status->assembler.dataHeader.getEXSAP();

    // The peer is the only channel identity carried at this boundary. Remember
    // any valid inbound PDU so DLD OTAR can return KMMs without conventional
    // packet-data registration (TIA-102.AACA makes DLD registration optional).
    // Registration PDUs establish location only after the binding is accepted.
    if (sap != PDUSAP::CONV_DATA_REG && m_locationRegistry.learnFromInbound()) {
        uint32_t inboundLlId = status->assembler.getExtendedAddress() ?
            status->assembler.dataHeader.getSrcLLId() : status->assembler.dataHeader.getLLId();
        if (inboundLlId != 0U && inboundLlId != WUID_ALL) {
            ConventionalLocation location;
            location.peerId = peerId;
            location.lastSeen = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            m_locationRegistry.updateConventional(inboundLlId, location);
        }
    }

    // SNDCP user data (SN-Data) is an IPv4 datagram behind a 2-octet SNDCP header on the
    // user data SAP; strip the header and handle the datagram as packet data
    if (sap == PDUSAP::USER_DATA && status->assembler.dataHeader.getHeaderOffset() == 2U &&
        status->pduUserDataLength > 2U) {
        const uint8_t sndcpType = (status->pduUserData[0U] >> 4) & 0x0FU;
        if (sndcpType == SNDCP_PDUType::RF_CONFIRMED || sndcpType == SNDCP_PDUType::RF_UNCONFIRMED) {
            if (!processSNDCPUserData(status, peerId))
                return;
            sap = PDUSAP::PACKET_DATA;
        }
    }

    // handle standard P25 service access points
    switch (sap) {
    case PDUSAP::ARP:
    {
#if !defined(_WIN32)
        // is the host virtual tunneling enabled?
        if (!m_network->m_host->m_vtunEnabled)
            break;

        uint32_t fneIPv4 = __IP_FROM_STR(m_network->m_host->m_tun->getIPv4());

        if (status->pduUserDataLength < P25_PDU_ARP_PCKT_LENGTH) {
            LogError(LOG_P25, P25_PDU_STR ", ARP packet too small, %u bytes (need %u)",
                status->pduUserDataLength, P25_PDU_ARP_PCKT_LENGTH);
            break;
        }

        uint8_t arpPacket[P25_PDU_ARP_PCKT_LENGTH];
        ::memset(arpPacket, 0x00U, P25_PDU_ARP_PCKT_LENGTH);
        ::memcpy(arpPacket, status->pduUserData, P25_PDU_ARP_PCKT_LENGTH);

        uint16_t opcode = GET_UINT16(arpPacket, 6U);
        uint32_t srcHWAddr = GET_UINT24(arpPacket, 8U);
        uint32_t srcProtoAddr = GET_UINT32(arpPacket, 11U);
        //uint32_t tgtHWAddr = GET_UINT24(arpPacket, 15U);
        uint32_t tgtProtoAddr = GET_UINT32(arpPacket, 18U);

        if (opcode == P25_PDU_ARP_REQUEST) {
            LogInfoEx(LOG_P25, P25_PDU_STR ", ARP request, who has %s? tell %s (%u)", __IP_FROM_UINT(tgtProtoAddr).c_str(), __IP_FROM_UINT(srcProtoAddr).c_str(), srcHWAddr);
            if (fneIPv4 == tgtProtoAddr) {
                write_PDU_ARP_Reply(fneIPv4, srcHWAddr, srcProtoAddr, WUID_FNE);
            } else {
                write_PDU_ARP_Reply(tgtProtoAddr, srcHWAddr, srcProtoAddr);
            }
        } else if (opcode == P25_PDU_ARP_REPLY) {
            LogInfoEx(LOG_P25, P25_PDU_STR ", ARP reply, %s is at %u", __IP_FROM_UINT(srcProtoAddr).c_str(), srcHWAddr);
            if (fneIPv4 == srcProtoAddr) {
                LogWarning(LOG_P25, P25_PDU_STR ", ARP reply, %u is trying to masquerade as us...", srcHWAddr);
            } else {
                m_neighborCache.observe(srcHWAddr, srcProtoAddr);

                // is the SU ready for the next packet?
                m_dataLinkManager.setReady(srcHWAddr, true);
            }
        }
#else
        break;
#endif // !defined(_WIN32)
    }
    break;
    case PDUSAP::PACKET_DATA:
    {
#if !defined(_WIN32)
        // is the host virtual tunneling enabled?
        if (!m_network->m_host->m_vtunEnabled)
            break;

        uint32_t srcLlId = status->assembler.dataHeader.getSrcLLId();
        if (!status->assembler.getExtendedAddress())
            srcLlId = status->assembler.dataHeader.getLLId();
        uint32_t dstLlId = status->assembler.dataHeader.getLLId();
        if (!status->assembler.getExtendedAddress())
            dstLlId = WUID_FNE;

        IPDecodeResult decoded = m_scepService.decode(status->pduUserData,
            status->pduUserDataLength);
        if (decoded.result != ConvergenceResult::OK) {
            LogError(LOG_P25, P25_PDU_STR ", SCEP uplink decode rejected, length = %u, reason = %u",
                status->pduUserDataLength, uint8_t(decoded.result));
            break;
        }
        const IPv4Packet& ipPacket = decoded.packet;

        // provisioned static entries become typed bindings on first use -- ARP
        // observations are intentionally not consulted for authorization
        getIPAddress(srcLlId);
        ConvergenceResult authorization =
            m_scepService.authorizeUplink(srcLlId, ipPacket);
        if (authorization != ConvergenceResult::OK) {
            LogWarning(LOG_P25, P25_PDU_STR ", SCEP uplink unauthorized, llId = %u, srcIp = %s, reason = %u",
                srcLlId, __IP_FROM_UINT(ipPacket.sourceAddress).c_str(), uint8_t(authorization));
            write_PDU_Ack_Response(PDUAckClass::NACK, PDUAckType::NACK_INVL_USER,
                status->assembler.dataHeader.getNs(), srcLlId,
                status->assembler.getExtendedAddress(), dstLlId);
            break;
        }

        uint32_t networkSrcAddr = htonl(ipPacket.sourceAddress);
        uint32_t networkDstAddr = htonl(ipPacket.destinationAddress);
        uint16_t pktLen = ipPacket.totalLength;

        char srcIp[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &networkSrcAddr, srcIp, INET_ADDRSTRLEN);

        char dstIp[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &networkDstAddr, dstIp, INET_ADDRSTRLEN);

        uint8_t proto = ipPacket.protocol;

        // decide whether this datagram also needs CAI delivery, but do not
        // reflect it until sequence/duplicate validation has succeeded
        bool reflectBroadcast = status->assembler.dataHeader.getLLId() == WUID_ALL;
        uint32_t routedLlId = m_scepService.routeDownlink(ipPacket.destinationAddress);
        bool reflectRouted = routedLlId != 0U;
        bool handled = reflectBroadcast || reflectRouted;

        // sequence validation - check N(S) against V(R)
        uint8_t receivedNs = status->assembler.dataHeader.getNs();
        bool synchronize = status->assembler.dataHeader.getSynchronize();

        uint8_t expectedNs = 0U;
        uint32_t packetFingerprint = DataLinkManager::fingerprint(
            status->pduUserData, pktLen);
        ReceiveSequenceResult sequenceResult =
            m_dataLinkManager.acceptReceiveSequence(srcLlId, receivedNs, synchronize,
                packetFingerprint, expectedNs);
        if (sequenceResult == ReceiveSequenceResult::DUPLICATE_FRAME) {
            // re-ACK a duplicate, but never deliver the IP datagram twice
            if (status->assembler.getExtendedAddress()) {
                write_PDU_Ack_Response(PDUAckClass::ACK, PDUAckType::ACK, receivedNs,
                    srcLlId, true, dstLlId);
            } else {
                write_PDU_Ack_Response(PDUAckClass::ACK, PDUAckType::ACK, receivedNs,
                    srcLlId, false);
            }
            break;
        }
        if (sequenceResult == ReceiveSequenceResult::OUT_OF_SEQUENCE) {
            // out of sequence - send NACK_OUT_OF_SEQ
            LogWarning(LOG_P25, P25_PDU_STR ", NACK_OUT_OF_SEQ, llId %u, expected N(S) %u or %u, received N(S) = %u", 
                srcLlId, expectedNs, (expectedNs + 1) % 8, receivedNs);
            if (status->assembler.getExtendedAddress()) {
                write_PDU_Ack_Response(PDUAckClass::NACK, PDUAckType::NACK_OUT_OF_SEQ, expectedNs, srcLlId, true, dstLlId);
            } else {
                write_PDU_Ack_Response(PDUAckClass::NACK, PDUAckType::NACK_OUT_OF_SEQ, expectedNs, srcLlId, false);
            }
            break; // don't process out-of-sequence packet
        }

        if (handled) {
            LogInfoEx(LOG_P25, "PDU -> VTUN, IP Data, repeated to CAI, dstIp = %s (%u)",
                dstIp, reflectBroadcast ? WUID_ALL : routedLlId);
            dispatchUserFrameToFNE(status->assembler.dataHeader,
                status->assembler.getExtendedAddress(), status->assembler.getAuxiliaryES(),
                status->pduUserData);
        }

        // transmit packet to IP network
        LogInfoEx(LOG_P25, "PDU -> VTUN, IP Data, srcIp = %s (%u), dstIp = %s (%u), pktLen = %u, proto = %02X%s", 
            srcIp, srcLlId, dstIp, dstLlId, pktLen, proto, (proto == 0x01) ? " (ICMP)" : "");

        DECLARE_UINT8_ARRAY(ipFrame, pktLen);
        ::memcpy(ipFrame, status->pduUserData, pktLen);
#if DEBUG_P25_PDU_DATA
        Utils::dump(1U, "P25, P25PacketData::dispatch(), ipFrame", ipFrame, pktLen);
#endif
        if (!m_network->m_host->m_tun->write(ipFrame, pktLen)) {
            LogError(LOG_P25, P25_PDU_STR ", failed to write IP frame to virtual tunnel, len %u", pktLen);
        }

        // if the packet is unhandled and sent off to VTUN; ack the packet so the sender knows we received it
        if (!handled) {
            //LogDebugEx(LOG_P25, "P25PacketData::dispatch()", "marking llId %u ready for next packet (proto = %02X)", srcLlId, proto);
            if (status->assembler.getExtendedAddress()) {
                m_dataLinkManager.setReady(srcLlId, true);
                write_PDU_Ack_Response(PDUAckClass::ACK, PDUAckType::ACK, receivedNs, srcLlId, true, dstLlId);
            } else {
                m_dataLinkManager.setReady(srcLlId, true);
                write_PDU_Ack_Response(PDUAckClass::ACK, PDUAckType::ACK, receivedNs, srcLlId, false);
            }
        }
#endif // !defined(_WIN32)
    }
    break;
    case PDUSAP::CONV_DATA_REG:
    {
        LogInfoEx(LOG_P25, P25_PDU_STR ", CONV_DATA_REG (Conventional Data Registration), peer = %u, blocksToFollow = %u",
            peerId, status->assembler.dataHeader.getBlocksToFollow());

        processConvDataReg(status);
    }
    break;
    case PDUSAP::SNDCP_CTRL_DATA:
    {
        LogInfoEx(LOG_P25, P25_PDU_STR ", SNDCP_CTRL_DATA (SNDCP Control Data), peer = %u, blocksToFollow = %u",
            peerId, status->assembler.dataHeader.getBlocksToFollow());

        processSNDCPControl(status);
    }
    break;
    case PDUSAP::UNENC_KMM:
    case PDUSAP::ENC_KMM:
    {
        LogInfoEx(LOG_P25, P25_PDU_STR ", KMM (Key Management Message), peer = %u, blocksToFollow = %u",
            peerId, status->assembler.dataHeader.getBlocksToFollow());

        bool encrypted = (status->assembler.dataHeader.getSAP() == PDUSAP::ENC_KMM ||
            status->assembler.dataHeader.getSAP() == PDUSAP::ENC_USER_DATA);
        uint8_t algId = P25DEF::ALGO_UNENCRYPT;
        uint16_t kId = 0U;
        uint8_t mi[MI_LENGTH_BYTES];
        ::memset(mi, 0x00U, MI_LENGTH_BYTES);

        // if this was transported as encrypted user data with auxiliary ES,
        // the KMM appears as UNENC_KMM via EXSAP but is still encrypted
        if (status->assembler.getAuxiliaryES() && status->assembler.dataHeader.getSAP() == PDUSAP::ENC_USER_DATA) {
            algId = status->assembler.dataHeader.getAlgId();
            kId = status->assembler.dataHeader.getKId();
            status->assembler.dataHeader.getMI(mi);
        }

        m_network->m_p25OTARService->processDLD(status->pduUserData, status->pduUserDataLength, status->llId, 
            status->assembler.dataHeader.getNs(), encrypted, algId, kId, encrypted ? mi : nullptr);
    }
    break;
    default:
        dispatchToFNE(peerId);
        break;
    }
}

/* Helper to dispatch PDU user data back to the FNE network. */

void P25PacketData::dispatchToFNE(uint32_t peerId)
{
    RxStatus* status = m_status[peerId];

    uint32_t srcId = (status->assembler.getExtendedAddress()) ? status->assembler.dataHeader.getSrcLLId() : status->assembler.dataHeader.getLLId();
    uint32_t dstId = status->assembler.dataHeader.getLLId();

    std::vector<DataRoute> routes;
    bool groupDelivery = dstId == WUID_ALL || m_network->m_packetDataBroadcast;
    if (groupDelivery) {
        std::vector<uint32_t> availablePeers;
        for (const auto& peer : m_network->peersSnapshot())
            availablePeers.push_back(peer.first);

        for (const auto& peer : m_network->m_host->m_peerNetworks) {
            if (peer.second->isEnabled())
                availablePeers.push_back(peer.second->getPeerId());
        }

        routes = m_locationRegistry.resolveGroup(availablePeers);
    }
    else {
        uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        DataRoute route = m_locationRegistry.resolve(dstId, AccessMode::CONVENTIONAL, now);
        if (!route.valid) {
            LogWarning(LOG_P25, P25_PDU_STR ", no RF route for relayed packet, llId = %u", dstId);
            return;
        }

        routes.push_back(route);
    }

    auto selectedPeer = [&routes](uint32_t candidatePeerId) {
        return std::any_of(routes.cbegin(), routes.cend(), [candidatePeerId](const DataRoute& route) { return route.peerId == candidatePeerId; });
    };

    /*
    ** MASTER TRAFFIC
    */

    // repeat traffic to the connected peers
    if (m_network->peerCount() > 0U) {
        for (const auto& peer : m_network->peersSnapshot()) {
            if (peerId != peer.first && selectedPeer(peer.first)) {
                write_PDU_User(peer.first, peerId, nullptr, status->assembler.dataHeader, status->assembler.getExtendedAddress(),
                    status->assembler.getAuxiliaryES(), status->pduUserData);
                if (m_debug) {
                    LogDebugEx(LOG_P25, "P25PacketData::dispatchToFNE()", "srcPeer = %u, dstPeer = %u, duid = $%02X, srcId = %u, dstId = %u", 
                        peerId, peer.first, DUID::PDU, srcId, dstId);
                }
            }
        }
    }

    /*
    ** PEER TRAFFIC (e.g. upstream networks this FNE is peered to)
    */

    // repeat traffic to neighbor FNE peers
    if (m_network->m_host->m_peerNetworks.size() > 0U) {
        for (auto peer : m_network->m_host->m_peerNetworks) {
            uint32_t dstPeerId = peer.second->getPeerId();

            // don't try to repeat traffic to the source peer...if this traffic
            // is coming from a neighbor FNE peer
            if (dstPeerId != peerId && selectedPeer(dstPeerId)) {
                // skip peer if it isn't enabled
                if (!peer.second->isEnabled()) {
                    continue;
                }

                // skip peer if packet data is disabled
                if (peer.second->isPacketDataDisabled()) {
                    continue;
                }

                write_PDU_User(dstPeerId, peerId, peer.second, status->assembler.dataHeader, status->assembler.getExtendedAddress(),
                    status->assembler.getAuxiliaryES(), status->pduUserData);
                if (m_debug) {
                    LogDebugEx(LOG_P25, "P25PacketData::dispatchToFNE()", "srcPeer = %u, dstPeer = %u, duid = $%02X, srcId = %u, dstId = %u", 
                        peerId, dstPeerId, DUID::PDU, srcId, dstId);
                }
            }
        }
    }
}

/* Determines whether an outbound PDU requires a new LLC send sequence. */

bool P25PacketData::requiresSendSequence(uint8_t format, bool retransmit)
{
    return !retransmit && format == PDUFormatType::CONFIRMED;
}

/* Helper to dispatch PDU user data back to the local FNE network. (Will not transmit to neighbor FNE peers.) */

bool P25PacketData::dispatchUserFrameToFNE(DataHeader& dataHeader, bool extendedAddress, bool auxiliaryES, uint8_t* pduUserData, bool retransmit)
{
    uint32_t srcId = (extendedAddress) ? dataHeader.getSrcLLId() : dataHeader.getLLId();
    uint32_t dstId = dataHeader.getLLId();

    std::vector<DataRoute> routes;
    if (dstId == WUID_ALL || m_network->m_packetDataBroadcast) {
        std::vector<uint32_t> availablePeers;
        for (const auto& peer : m_network->peersSnapshot())
            availablePeers.push_back(peer.first);

        routes = m_locationRegistry.resolveGroup(availablePeers);
    }
    else {
        uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        DataRoute route = m_locationRegistry.resolve(dstId, AccessMode::CONVENTIONAL, now);
        if (route.valid)
            routes.push_back(route);
    }

    // if no routes are available, log a warning and return false
    if (routes.empty()) {
        LogWarning(LOG_P25, P25_PDU_STR ", no RF route for downlink, llId = %u", dstId);
        return false;
    }

    // N(S) and SYN exist only in confirmed-data headers; Responses, unconfirmed
    // data, and AMBT packets must not consume V(S); a retransmission keeps the
    // N(S) already in its header so the SU can discard a duplicate
    if (requiresSendSequence(dataHeader.getFormat(), retransmit)) {
        bool synchronize = false;
        uint8_t sendSequence = m_dataLinkManager.nextSendSequence(srcId, synchronize);
        if (synchronize)
            dataHeader.setSynchronize(true);
        dataHeader.setNs(sendSequence);
    }

    // dispatch the user frame to each resolved RF route
    bool dispatched = false;
    for (const DataRoute& route : routes) {
        TrafficNetwork::PeerConnectionPtr localPeer = m_network->findPeer(route.peerId);
        if (localPeer != nullptr) {
            dispatched = write_PDU_User(route.peerId, m_network->m_peerId, nullptr, dataHeader,
                extendedAddress, auxiliaryES, pduUserData) || dispatched;
        }
        else {
            for (const auto& peer : m_network->m_host->m_peerNetworks) {
                if (peer.second->getPeerId() == route.peerId && peer.second->isEnabled()) {
                    dispatched = write_PDU_User(route.peerId, m_network->m_peerId, peer.second,
                        dataHeader, extendedAddress, auxiliaryES, pduUserData) || dispatched;
                    break;
                }
            }
        }

        if (m_debug) {
            LogDebugEx(LOG_P25, "P25PacketData::dispatchUserFrameToFNE()", "dstPeer = %u, duid = $%02X, srcId = %u, dstId = %u", route.peerId, DUID::PDU, srcId, dstId);
        }
    }
    return dispatched;
}

/* Helper used to process SNDCP user data (SN-Data) from PDU data. */

bool P25PacketData::processSNDCPUserData(RxStatus* status, uint32_t peerId)
{
    const uint32_t llId = status->assembler.dataHeader.getLLId();
    const uint8_t sndcpType = (status->pduUserData[0U] >> 4) & 0x0FU;
    const uint8_t nsapi = status->pduUserData[0U] & 0x0FU;

    // only uncompressed datagrams are supported; the context accept negotiates none
    if (status->pduUserData[1U] != 0x00U) {
        LogWarning(LOG_P25, P25_PDU_STR ", SNDCP user data with unsupported compression, llId = %u, pcomp/dcomp = $%02X",
            llId, status->pduUserData[1U]);
        return false;
    }

    LogInfoEx(LOG_P25, P25_PDU_STR ", SNDCP user data, llId = %u, pduType = $%02X, nsapi = %u, length = %u", llId, sndcpType,
        nsapi, status->pduUserDataLength - 2U);

    // SN-Data is valid only for a context accepted by this FNE; requiring the
    // negotiated NSAPI also prevents a deactivated context from being recreated by data
    {
        const uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();

        std::lock_guard<std::mutex> guard(m_sndcpContextLock);
        auto it = m_sndcpContexts.find(llId);
        if (it == m_sndcpContexts.end() || !it->second.active || it->second.nsapi != nsapi) {
            LogWarning(LOG_P25, P25_PDU_STR ", SNDCP user data without an active matching context, llId = %u, nsapi = %u", llId, nsapi);
            return false;
        }

        it->second.vcPeerId = peerId;
        it->second.onChannelUntil = now + SNDCP_ON_CHANNEL_MS;
    }

    // strip the SNDCP header, leaving a bare IPv4 datagram
    ::memmove(status->pduUserData, status->pduUserData + 2U, status->pduUserDataLength - 2U);
    status->pduUserDataLength -= 2U;

    return true;
}

/* Dispatches an activation response and publishes the accepted SNDCP context. */

bool P25PacketData::commitSNDCPActivation(DataHeader& responseHeader, uint8_t* responseData,
    uint32_t llId, uint8_t nsapi, uint32_t ipAddress, DataBindingOrigin origin)
{
    if (llId == 0U || llId == WUID_ALL || ipAddress == 0U)
        return false;

    // reject an address already assigned to another logical link ID
    const IPBinding* owner = m_bindingRegistry.findByIPAddress(ipAddress);
    if (owner != nullptr && owner->link.llId != llId) {
        LogWarning(LOG_P25, P25_PDU_STR ", SNDCP address already assigned, llId = %u, ipAddr = %s, owner = %u", llId, __IP_FROM_UINT(ipAddress).c_str(), owner->link.llId);
        return false;
    }

    // dispatch the activation response before publishing the accepted context
    if (!dispatchUserFrameToFNE(responseHeader, false, false, responseData)) {
        LogWarning(LOG_P25, P25_PDU_STR ", failed to dispatch SNDCP context activation response, llId = %u", llId);
        return false;
    }

    IPBinding binding;
    binding.link.llId = llId;
    binding.ipAddress = ipAddress;
    binding.accessMode = DataAccessMode::TRUNKED;
    binding.convergenceMode = DataConvergenceMode::SNDCP;
    binding.origin = origin;
    binding.nsapi = nsapi;
    binding.hasNSAPI = true;
    binding.authorized = true;
    if (!m_bindingRegistry.upsert(binding)) {
        LogError(LOG_P25, P25_PDU_STR ", failed to commit SNDCP context binding, llId = %u, ipAddr = %s",
            llId, __IP_FROM_UINT(ipAddress).c_str());
        return false;
    }

    m_neighborCache.observe(llId, ipAddress);
    m_dataLinkManager.setReady(llId, true);

    // scope is intentional
    {
        std::lock_guard<std::mutex> guard(m_sndcpContextLock);
        SNDCPContext& ctx = m_sndcpContexts[llId];
        ctx.active = true;
        ctx.nsapi = nsapi;
    }

    clearSNDCPPendingAck(llId);

    return true;
}

/* Helper used to process conventional data registration from PDU data. */

bool P25PacketData::processConvDataReg(RxStatus* status)
{
    if (status == nullptr || status->pduUserData == nullptr) {
        LogError(LOG_P25, P25_PDU_STR ", truncated conventional registration payload");
        return false;
    }

    ConventionalRegistration registration;
    if (!ConventionalRegistration::decode(status->pduUserData,
        status->pduUserDataLength, registration)) {
        LogError(LOG_P25, P25_PDU_STR ", invalid conventional registration payload");
        return false;
    }

    ConventionalRegistrationProvisioning provisioning;
    lookups::RadioId rid = m_network->m_ridLookup->find(registration.llId);
    provisioning.known = !rid.radioDefault();
    provisioning.enabled = provisioning.known && rid.radioEnabled();
    provisioning.allowDynamicAddress = provisioning.enabled && rid.radioIPAddress().empty();
    if (provisioning.enabled && !rid.radioIPAddress().empty())
        provisioning.staticIPAddress = __IP_FROM_STR(rid.radioIPAddress());

    uint32_t headerLlId = status->assembler.getExtendedAddress() ?
        status->assembler.dataHeader.getSrcLLId() : status->assembler.dataHeader.getLLId();
    ConventionalRegistrationResult result = m_conventionalDataService.process(
        status->pduUserData, status->pduUserDataLength, headerLlId, provisioning);

    if (result.decision == RegistrationDecision::DISCONNECTED) {
        m_neighborCache.erase(registration.llId);
        m_locationRegistry.erase(registration.llId, AccessMode::CONVENTIONAL);
        LogInfoEx(LOG_P25, P25_PDU_STR ", DISCONNECT, llId = %u", registration.llId);
        return true;
    }

    if (result.decision == RegistrationDecision::ACCEPT) {
        ConventionalLocation location;
        location.peerId = status->peerId;
        location.lastSeen = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        m_locationRegistry.updateConventional(registration.llId, location);
    }

    // only the FNE emits the registration decision -- the host merely validates
    // and forwards the request, so an ACCEPT always reflects installed state
    uint8_t responseData[ConventionalRegistration::LENGTH];
    if (!result.response.encode(responseData, sizeof(responseData)))
        return false;

    data::DataHeader responseHeader;
    responseHeader.setFormat(PDUFormatType::CONFIRMED);
    // echo the subscriber's MFID; a radio that registers with a manufacturer MFID
    // rejects a standard-MFID response as undeliverable
    responseHeader.setMFId(status->assembler.dataHeader.getMFId());
    responseHeader.setAckNeeded(true);
    responseHeader.setOutbound(true);
    responseHeader.setSAP(PDUSAP::CONV_DATA_REG);
    responseHeader.setLLId(registration.llId);
    responseHeader.calculateLength(sizeof(responseData));
    dispatchUserFrameToFNE(responseHeader, false, false, responseData);

    if (result.decision == RegistrationDecision::ACCEPT) {
        LogInfoEx(LOG_P25, P25_PDU_STR ", registration ACCEPT, llId = %u, ipAddr = %s",
            registration.llId, __IP_FROM_UINT(result.response.ipAddress).c_str());
        return true;
    }

    LogWarning(LOG_P25, P25_PDU_STR ", registration DENY, llId = %u, reason = %u (%s)",
        registration.llId, uint8_t(result.denyReason), ConventionalDataService::denyReasonToString(result.denyReason).c_str());
    return false;
}

/* Helper used to process SNDCP control data from PDU data. */

bool P25PacketData::processSNDCPControl(RxStatus* status)
{
    if (status == nullptr || status->pduUserData == nullptr) {
        LogWarning(LOG_P25, P25_PDU_STR ", truncated SNDCP control packet");
        return false;
    }

    std::unique_ptr<sndcp::SNDCPPacket> packet = SNDCPFactory::create(
        status->pduUserData, status->pduUserDataLength);
    if (packet == nullptr) {
        LogWarning(LOG_P25, P25_PDU_STR ", undecodable SNDCP packet");
        return false;
    }

    uint32_t llId = status->assembler.dataHeader.getLLId();

    switch (packet->getPDUType()) {
        case SNDCP_PDUType::ACT_TDS_CTX:
        {
            SNDCPCtxActRequest* isp = static_cast<SNDCPCtxActRequest*>(packet.get());
            LogInfoEx(LOG_P25, P25_PDU_STR ", SNDCP context activation request, llId = %u, nsapi = %u, ipAddr = %s, nat = $%02X, dsut = $%02X, mdpco = $%02X", llId,
                isp->getNSAPI(), __IP_FROM_UINT(isp->getIPAddress()).c_str(), isp->getNAT(), isp->getDSUT(), isp->getMDPCO());

            // the request is a confirmed PDU and needs its own ACK; the accept or reject
            // that follows is a separate PDU and does not acknowledge it
            write_PDU_Ack_Response(PDUAckClass::ACK, PDUAckType::ACK,
                status->assembler.dataHeader.getNs(), llId, false);

            // check if subscriber is provisioned (from RID table)
            lookups::RadioId rid = m_network->m_ridLookup->find(llId);
            if (rid.radioDefault() || !rid.radioEnabled()) {
                uint8_t txPduUserData[P25_MAX_PDU_BLOCKS * P25_PDU_UNCONFIRMED_LENGTH_BYTES];
                ::memset(txPduUserData, 0x00U, P25_MAX_PDU_BLOCKS * P25_PDU_UNCONFIRMED_LENGTH_BYTES);

                std::unique_ptr<SNDCPCtxActReject> osp = std::make_unique<SNDCPCtxActReject>();
                osp->setNSAPI(isp->getNSAPI());
                osp->setRejectCode(SNDCPRejectReason::SU_NOT_PROVISIONED);
                osp->encode(txPduUserData);

                // Build response header
                data::DataHeader rspHeader;
                rspHeader.setFormat(PDUFormatType::CONFIRMED);
                rspHeader.setMFId(MFG_STANDARD);
                rspHeader.setAckNeeded(true);
                rspHeader.setOutbound(true);
                rspHeader.setSAP(PDUSAP::SNDCP_CTRL_DATA);
                rspHeader.setLLId(llId);
                rspHeader.setBlocksToFollow(1U);
                rspHeader.calculateLength(2U);

                dispatchUserFrameToFNE(rspHeader, false, false, txPduUserData);

                LogWarning(LOG_P25, P25_PDU_STR ", SNDCP context activation reject, llId = %u, reason = SU_NOT_PROVISIONED", llId);
                return true;
            }

            // handle different network address types
            switch (isp->getNAT()) {
                case SNDCPNAT::IPV4_STATIC_ADDR:
                {
                    // get static IP from RID table
                    uint32_t staticIP = 0U;
                    if (!rid.radioDefault()) {
                        std::string addr = rid.radioIPAddress();
                        staticIP = __IP_FROM_STR(addr);
                    }

                    if (staticIP == 0U) {
                        // no static IP configured - reject
                        uint8_t txPduUserData[P25_MAX_PDU_BLOCKS * P25_PDU_UNCONFIRMED_LENGTH_BYTES];
                        ::memset(txPduUserData, 0x00U, P25_MAX_PDU_BLOCKS * P25_PDU_UNCONFIRMED_LENGTH_BYTES);

                        std::unique_ptr<SNDCPCtxActReject> osp = std::make_unique<SNDCPCtxActReject>();
                        osp->setNSAPI(isp->getNSAPI());
                        osp->setRejectCode(SNDCPRejectReason::STATIC_IP_ALLOCATION_UNSUPPORTED);
                        osp->encode(txPduUserData);

                        data::DataHeader rspHeader;
                        rspHeader.setFormat(PDUFormatType::CONFIRMED);
                        rspHeader.setMFId(MFG_STANDARD);
                        rspHeader.setAckNeeded(true);
                        rspHeader.setOutbound(true);
                        rspHeader.setSAP(PDUSAP::SNDCP_CTRL_DATA);
                        rspHeader.setLLId(llId);
                        rspHeader.setBlocksToFollow(1U);
                        rspHeader.calculateLength(2U);

                        dispatchUserFrameToFNE(rspHeader, false, false, txPduUserData);

                        LogWarning(LOG_P25, P25_PDU_STR ", SNDCP context activation reject, llId = %u, reason = STATIC_IP_ALLOCATION_UNSUPPORTED", llId);
                        return true;
                    }

                    // accept with static IP
                    uint8_t txPduUserData[P25_MAX_PDU_BLOCKS * P25_PDU_UNCONFIRMED_LENGTH_BYTES];
                    ::memset(txPduUserData, 0x00U, P25_MAX_PDU_BLOCKS * P25_PDU_UNCONFIRMED_LENGTH_BYTES);

                    std::unique_ptr<SNDCPCtxActAccept> osp = std::make_unique<SNDCPCtxActAccept>();
                    osp->setNSAPI(isp->getNSAPI());
                    osp->setPriority(4U);
                    osp->setReadyTimer(SNDCPReadyTimer::TEN_SECONDS);
                    osp->setStandbyTimer(SNDCPStandbyTimer::FOUR_HOURS);
                    osp->setNAT(SNDCPNAT::IPV4_STATIC_ADDR);
                    osp->setIPAddress(staticIP);
                    osp->setMTU(SNDCP_MTU_510);
                    osp->setMDPCO(isp->getMDPCO());
                    osp->encode(txPduUserData);

                    data::DataHeader rspHeader;
                    rspHeader.setFormat(PDUFormatType::CONFIRMED);
                    rspHeader.setMFId(MFG_STANDARD);
                    rspHeader.setAckNeeded(true);
                    rspHeader.setOutbound(true);
                    rspHeader.setSAP(PDUSAP::SNDCP_CTRL_DATA);
                    rspHeader.setLLId(llId);
                    rspHeader.setBlocksToFollow(1U);
                    rspHeader.calculateLength(13U);

                    // dispatch the activation response before publishing the accepted context
                    if (!commitSNDCPActivation(rspHeader, txPduUserData, llId, isp->getNSAPI(), staticIP, DataBindingOrigin::SNDCP_STATIC))
                        return false;

                    LogInfoEx(LOG_P25, P25_PDU_STR ", SNDCP context activation accept, llId = %u, ipAddr = %s (static)", 
                        llId, __IP_FROM_UINT(staticIP).c_str());
                }
                break;

                case SNDCPNAT::IPV4_DYN_ADDR:
                {
                    // allocate dynamic IP
                    uint32_t dynamicIP = allocateIPAddress(llId);
                    if (dynamicIP == 0U) {
                        // IP pool exhausted - reject
                        uint8_t txPduUserData[P25_MAX_PDU_BLOCKS * P25_PDU_UNCONFIRMED_LENGTH_BYTES];
                        ::memset(txPduUserData, 0x00U, P25_MAX_PDU_BLOCKS * P25_PDU_UNCONFIRMED_LENGTH_BYTES);

                        std::unique_ptr<SNDCPCtxActReject> osp = std::make_unique<SNDCPCtxActReject>();
                        osp->setNSAPI(isp->getNSAPI());
                        osp->setRejectCode(SNDCPRejectReason::DYN_IP_POOL_EMPTY);
                        osp->encode(txPduUserData);

                        data::DataHeader rspHeader;
                        rspHeader.setFormat(PDUFormatType::CONFIRMED);
                        rspHeader.setMFId(MFG_STANDARD);
                        rspHeader.setAckNeeded(true);
                        rspHeader.setOutbound(true);
                        rspHeader.setSAP(PDUSAP::SNDCP_CTRL_DATA);
                        rspHeader.setLLId(llId);
                        rspHeader.setBlocksToFollow(1U);
                        rspHeader.calculateLength(2U);

                        dispatchUserFrameToFNE(rspHeader, false, false, txPduUserData);

                        LogWarning(LOG_P25, P25_PDU_STR ", SNDCP context activation reject, llId = %u, reason = DYN_IP_POOL_EMPTY", llId);
                        return true;
                    }

                    // accept with dynamic IP
                    uint8_t txPduUserData[P25_MAX_PDU_BLOCKS * P25_PDU_UNCONFIRMED_LENGTH_BYTES];
                    ::memset(txPduUserData, 0x00U, P25_MAX_PDU_BLOCKS * P25_PDU_UNCONFIRMED_LENGTH_BYTES);

                    std::unique_ptr<SNDCPCtxActAccept> osp = std::make_unique<SNDCPCtxActAccept>();
                    osp->setNSAPI(isp->getNSAPI());
                    osp->setPriority(4U);
                    osp->setReadyTimer(SNDCPReadyTimer::TEN_SECONDS);
                    osp->setStandbyTimer(SNDCPStandbyTimer::FOUR_HOURS);
                    osp->setNAT(SNDCPNAT::IPV4_DYN_ADDR);
                    osp->setIPAddress(dynamicIP);
                    osp->setMTU(SNDCP_MTU_510);
                    osp->setMDPCO(isp->getMDPCO());
                    osp->encode(txPduUserData);

                    data::DataHeader rspHeader;
                    rspHeader.setFormat(PDUFormatType::CONFIRMED);
                    rspHeader.setMFId(MFG_STANDARD);
                    rspHeader.setAckNeeded(true);
                    rspHeader.setOutbound(true);
                    rspHeader.setSAP(PDUSAP::SNDCP_CTRL_DATA);
                    rspHeader.setLLId(llId);
                    rspHeader.setBlocksToFollow(1U);
                    rspHeader.calculateLength(13U);

                    // dispatch the activation response before publishing the accepted context
                    if (!commitSNDCPActivation(rspHeader, txPduUserData, llId, isp->getNSAPI(), dynamicIP, DataBindingOrigin::SNDCP_DYNAMIC))
                        return false;

                    LogInfoEx(LOG_P25, P25_PDU_STR ", SNDCP context activation accept, llId = %u, ipAddr = %s (dynamic)", 
                        llId, __IP_FROM_UINT(dynamicIP).c_str());
                }
                break;

                default:
                {
                    // unsupported NAT type - reject
                    uint8_t txPduUserData[P25_MAX_PDU_BLOCKS * P25_PDU_UNCONFIRMED_LENGTH_BYTES];
                    ::memset(txPduUserData, 0x00U, P25_MAX_PDU_BLOCKS * P25_PDU_UNCONFIRMED_LENGTH_BYTES);
                    
                    std::unique_ptr<SNDCPCtxActReject> osp = std::make_unique<SNDCPCtxActReject>();
                    osp->setNSAPI(isp->getNSAPI());
                    osp->setRejectCode(SNDCPRejectReason::ANY_REASON);
                    osp->encode(txPduUserData);

                    data::DataHeader rspHeader;
                    rspHeader.setFormat(PDUFormatType::CONFIRMED);
                    rspHeader.setMFId(MFG_STANDARD);
                    rspHeader.setAckNeeded(true);
                    rspHeader.setOutbound(true);
                    rspHeader.setSAP(PDUSAP::SNDCP_CTRL_DATA);
                    rspHeader.setLLId(llId);
                    rspHeader.setBlocksToFollow(1U);
                    rspHeader.calculateLength(2U);

                    dispatchUserFrameToFNE(rspHeader, false, false, txPduUserData);

                    LogWarning(LOG_P25, P25_PDU_STR ", SNDCP context activation reject, llId = %u, reason = UNSUPPORTED_NAT", llId);
                }
                break;
            }
        }
        break;

        case SNDCP_PDUType::DEACT_TDS_CTX_REQ:
        {
            SNDCPCtxDeactivation* isp = static_cast<SNDCPCtxDeactivation*>(packet.get());
            LogInfoEx(LOG_P25, P25_PDU_STR ", SNDCP context deactivation request, llId = %u, deactType = %02X", llId,
                isp->getDeactType());

            m_neighborCache.erase(llId);
            const IPBinding* binding = m_bindingRegistry.findByLLId(llId);
            if (binding != nullptr && binding->convergenceMode == DataConvergenceMode::SNDCP)
                m_bindingRegistry.erase(llId);

            m_dataLinkManager.erase(llId);

            // scope is intentional
            {
                std::lock_guard<std::mutex> guard(m_sndcpContextLock);
                auto ctx = m_sndcpContexts.find(llId);
                if (ctx != m_sndcpContexts.end())
                    ctx->second.active = false;
            }

            clearSNDCPPendingAck(llId);

            // send ACK response
            write_PDU_Ack_Response(PDUAckClass::ACK, PDUAckType::ACK, 
                status->assembler.dataHeader.getNs(), llId, false);
        }
        break;

        default:
        break;
    } // switch (packet->getPDUType())

    return true;
}

/* Helper write ARP request to the network. */

void P25PacketData::write_PDU_ARP(uint32_t addr)
{
#if !defined(_WIN32)
    if (!m_network->m_host->m_vtunEnabled)
        return;

    uint8_t arpPacket[P25_PDU_ARP_PCKT_LENGTH];
    ::memset(arpPacket, 0x00U, P25_PDU_ARP_PCKT_LENGTH);

    SET_UINT16(P25_PDU_ARP_CAI_TYPE, arpPacket, 0U);            // Hardware Address Type
    SET_UINT16(PDUSAP::PACKET_DATA, arpPacket, 2U);             // Protocol Address Type
    arpPacket[4U] = P25_PDU_ARP_HW_ADDR_LENGTH;                 // Hardware Address Length
    arpPacket[5U] = P25_PDU_ARP_PROTO_ADDR_LENGTH;              // Protocol Address Length
    SET_UINT16(P25_PDU_ARP_REQUEST, arpPacket, 6U);             // Opcode

    SET_UINT24(WUID_FNE, arpPacket, 8U);                        // Sender Hardware Address

    std::string fneIPv4 = m_network->m_host->m_tun->getIPv4();
    SET_UINT32(__IP_FROM_STR(fneIPv4), arpPacket, 11U);         // Sender Protocol Address

    SET_UINT32(addr, arpPacket, 18U);                           // Target Protocol Address
#if DEBUG_P25_PDU_DATA
    Utils::dump(1U, "P25, P25PacketData::write_PDU_ARP(), arpPacket", arpPacket, P25_PDU_ARP_PCKT_LENGTH);
#endif
    LogInfoEx(LOG_P25, P25_PDU_STR ", ARP request, who has %s? tell %s (%u)", __IP_FROM_UINT(addr).c_str(), fneIPv4.c_str(), WUID_FNE);

    // assemble a P25 PDU frame header for transport...
    data::DataHeader rspHeader = data::DataHeader();
    rspHeader.setFormat(PDUFormatType::UNCONFIRMED);
    rspHeader.setMFId(MFG_STANDARD);
    rspHeader.setAckNeeded(false);
    rspHeader.setOutbound(true);
    rspHeader.setSAP(PDUSAP::EXT_ADDR);
    rspHeader.setLLId(WUID_ALL);
    rspHeader.setBlocksToFollow(1U);

    rspHeader.setEXSAP(PDUSAP::ARP);
    rspHeader.setSrcLLId(WUID_FNE);

    rspHeader.calculateLength(P25_PDU_ARP_PCKT_LENGTH);
    uint32_t pduLength = rspHeader.getPDULength();

    DECLARE_UINT8_ARRAY(pduUserData, pduLength);
    ::memcpy(pduUserData + P25_PDU_HEADER_LENGTH_BYTES, arpPacket, P25_PDU_ARP_PCKT_LENGTH);

    dispatchUserFrameToFNE(rspHeader, true, false, pduUserData);
#endif // !defined(_WIN32)
}

/* Helper write ARP reply to the network. */

void P25PacketData::write_PDU_ARP_Reply(uint32_t targetAddr, uint32_t requestorLlid, uint32_t requestorAddr, uint32_t targetLlid)
{
    if (!m_network->m_host->m_vtunEnabled)
        return;

    uint32_t tgtLlid = getLLIdAddress(targetAddr);
    if (targetLlid != 0U) {
        tgtLlid = targetLlid; // forcibly override
    }
    if (tgtLlid == 0U)
        return;

    uint8_t arpPacket[P25_PDU_ARP_PCKT_LENGTH];
    ::memset(arpPacket, 0x00U, P25_PDU_ARP_PCKT_LENGTH);

    SET_UINT16(P25_PDU_ARP_CAI_TYPE, arpPacket, 0U);            // Hardware Address Type
    SET_UINT16(PDUSAP::PACKET_DATA, arpPacket, 2U);             // Protocol Address Type
    arpPacket[4U] = P25_PDU_ARP_HW_ADDR_LENGTH;                 // Hardware Address Length
    arpPacket[5U] = P25_PDU_ARP_PROTO_ADDR_LENGTH;              // Protocol Address Length
    SET_UINT16(P25_PDU_ARP_REPLY, arpPacket, 6U);               // Opcode

    SET_UINT24(tgtLlid, arpPacket, 8U);                         // Sender Hardware Address
    SET_UINT32(targetAddr, arpPacket, 11U);                     // Sender Protocol Address

    SET_UINT24(requestorLlid, arpPacket, 15U);                  // Requestor Hardware Address
    SET_UINT32(requestorAddr, arpPacket, 18U);                  // Requestor Protocol Address
#if DEBUG_P25_PDU_DATA
    Utils::dump(1U, "P25, P25PacketData::write_PDU_ARP_Reply(), arpPacket", arpPacket, P25_PDU_ARP_PCKT_LENGTH);
#endif
    LogInfoEx(LOG_P25, P25_PDU_STR ", ARP reply, %s is at %u", __IP_FROM_UINT(targetAddr).c_str(), tgtLlid);

    // assemble a P25 PDU frame header for transport...
    data::DataHeader rspHeader = data::DataHeader();
    rspHeader.setFormat(PDUFormatType::UNCONFIRMED);
    rspHeader.setMFId(MFG_STANDARD);
    rspHeader.setAckNeeded(false);
    rspHeader.setOutbound(true);
    rspHeader.setSAP(PDUSAP::EXT_ADDR);
    rspHeader.setLLId(WUID_ALL);
    rspHeader.setBlocksToFollow(1U);

    rspHeader.setEXSAP(PDUSAP::ARP);
    rspHeader.setSrcLLId(WUID_FNE);

    rspHeader.calculateLength(P25_PDU_ARP_PCKT_LENGTH);
    uint32_t pduLength = rspHeader.getPDULength();

    DECLARE_UINT8_ARRAY(pduUserData, pduLength);
    ::memcpy(pduUserData + P25_PDU_HEADER_LENGTH_BYTES, arpPacket, P25_PDU_ARP_PCKT_LENGTH);

    dispatchUserFrameToFNE(rspHeader, true, false, pduUserData);
}

/* Helper to write user data as a P25 PDU packet. */

bool P25PacketData::write_PDU_User(uint32_t peerId, uint32_t srcPeerId, network::PeerNetwork* peerNet, data::DataHeader& dataHeader,
    bool extendedAddress, bool auxiliaryES, uint8_t* pduUserData)
{
    uint32_t streamId = m_network->createStreamId();
    uint16_t pktSeq = 0U;

    if (pduUserData == nullptr)
        pktSeq = RTP_END_OF_CALL_SEQ;

    UserContext* context = new UserContext();
    context->obj = this;
    context->peerId = peerId;
    context->srcPeerId = srcPeerId;
    context->peerNet = peerNet;
    context->header = new data::DataHeader(dataHeader);
    context->pktSeq = pktSeq;
    context->streamId = streamId;
    context->success = true;

    m_assembler->assemble(dataHeader, extendedAddress, auxiliaryES, pduUserData, nullptr, context);
    const bool success = context->success;
    delete context->header;
    delete context;
    return success;
}

/* Write data processed to the network. */

bool P25PacketData::writeNetwork(uint32_t peerId, uint32_t srcPeerId, network::PeerNetwork* peerNet, const DataHeader& dataHeader, const uint8_t currentBlock, 
    const uint8_t *data, uint32_t len, uint16_t pktSeq, uint32_t streamId)
{
    assert(data != nullptr);

    uint32_t messageLength = 0U;
    UInt8Array message = m_network->createP25_PDUMessage(messageLength, dataHeader, currentBlock, data, len);
    if (message == nullptr) {
        return false;
    }

    if (peerNet != nullptr) {
        return peerNet->writeMaster({ NET_FUNC::PROTOCOL, NET_SUBFUNC::PROTOCOL_SUBFUNC_P25 }, message.get(), messageLength, pktSeq, streamId);
    } else {
        return m_network->writePeer(peerId, srcPeerId, { NET_FUNC::PROTOCOL, NET_SUBFUNC::PROTOCOL_SUBFUNC_P25 }, message.get(), messageLength, pktSeq, streamId);
    }
}

/* Helper to determine if the logical link ID has an ARP entry. */

bool P25PacketData::hasARPEntry(uint32_t llId) const
{
    if (llId == 0U) {
        return false;
    }

    const RouteNeighbor* neighbor = m_neighborCache.findBySubscriberId(llId);
    return neighbor != nullptr && neighbor->ipAddress != 0U;
}

/* Helper to get the IP address for the given logical link ID. */

uint32_t P25PacketData::getIPAddress(uint32_t llId)
{
    if (llId == 0U) {
        return 0U;
    }

    const IPBinding* binding = m_bindingRegistry.findByLLId(llId);
    if (binding != nullptr && binding->authorized) {
        return binding->ipAddress;
    }

    // provisioned RID addresses are authoritative; ARP is discovery only and
    // must never create packet-data authorization
    lookups::RadioId rid = m_network->m_ridLookup->find(llId);
    if (!rid.radioDefault() && rid.radioEnabled() && !rid.radioIPAddress().empty()) {
        uint32_t ipAddr = __IP_FROM_STR(rid.radioIPAddress());
        if (ipAddr != 0U && m_conventionalDataService.installStatic(llId, ipAddr))
            return ipAddr;
    }

    return 0U;
}

/* Helper to get the logical link ID for the given IP address. */

uint32_t P25PacketData::getLLIdAddress(uint32_t addr)
{
    if (addr == 0U) {
        return 0U;
    }

    const IPBinding* binding = m_bindingRegistry.findByIPAddress(addr);
    if (binding != nullptr && binding->authorized)
        return binding->link.llId;

    // lookup IP from static RID table
    std::string ipAddr = __IP_FROM_UINT(addr);
    std::unordered_map<uint32_t, lookups::RadioId> ridTable = m_network->m_ridLookup->table();
    auto it = std::find_if(ridTable.begin(), ridTable.end(), [&](std::pair<const uint32_t, lookups::RadioId> x) {
        if (x.second.radioIPAddress() == ipAddr) {
            if (x.second.radioEnabled() && !x.second.radioDefault())
                return true;
        }
        return false; 
    });
    if (it != ridTable.end()) {
        if (m_conventionalDataService.installStatic(it->first, addr))
            return it->first;
    }

    return 0U;
}

/* Helper to allocate a dynamic IP address for SNDCP. */

uint32_t P25PacketData::allocateIPAddress(uint32_t llId)
{
    uint32_t existingIP = getIPAddress(llId);
    if (existingIP != 0U) {
        return existingIP;
    }

    // sequential allocation from configurable pool with uniqueness check
    static uint32_t nextIP = 0U;

    // initialize nextIP on first call
    if (nextIP == 0U) {
        nextIP = m_network->m_sndcpStartAddr;
    }

    // find next available IP not already in use
    uint32_t candidateIP = nextIP;
    const uint32_t poolSize = m_network->m_sndcpEndAddr - m_network->m_sndcpStartAddr + 1U;
    uint32_t attempts = 0U;

    while ((m_neighborCache.findByIPAddress(candidateIP) != nullptr ||
        m_bindingRegistry.findByIPAddress(candidateIP) != nullptr) && attempts < poolSize) {
        candidateIP++;

        // wrap around if we exceed the end address
        if (candidateIP > m_network->m_sndcpEndAddr) {
            candidateIP = m_network->m_sndcpStartAddr;
        }

        attempts++;
    }

    if (attempts >= poolSize) {
        LogError(LOG_P25, P25_PDU_STR ", SNDCP dynamic IP pool exhausted for llId = %u (pool: %s - %s)", 
            llId, __IP_FROM_UINT(m_network->m_sndcpStartAddr).c_str(), __IP_FROM_UINT(m_network->m_sndcpEndAddr).c_str());
        return 0U; // Pool exhausted
    }

    // allocate the unique IP
    uint32_t allocatedIP = candidateIP;
    nextIP = candidateIP + 1U;

    // wrap around for next allocation if needed
    if (nextIP > m_network->m_sndcpEndAddr) {
        nextIP = m_network->m_sndcpStartAddr;
    }

    LogInfoEx(LOG_P25, P25_PDU_STR ", SNDCP allocated dynamic IP %s to llId = %u (pool: %s - %s)", 
        __IP_FROM_UINT(allocatedIP).c_str(), llId, __IP_FROM_UINT(m_network->m_sndcpStartAddr).c_str(), __IP_FROM_UINT(m_network->m_sndcpEndAddr).c_str());

    return allocatedIP;
}

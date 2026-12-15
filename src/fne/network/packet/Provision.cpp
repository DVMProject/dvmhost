// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Converged FNE Software
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Bryan Biedenkapp, N2PLL
 * 
 */
#include "fne/Defines.h"
#include "common/network/Provisioning.h"
#include "common/network/udp/Socket.h"
#include "common/Log.h"
#include "fne/network/MetadataNetwork.h"

#include <ctime>

using namespace network;

// ---------------------------------------------------------------------------
//  Public Class Members
// ---------------------------------------------------------------------------

/* Handles NET_FUNC::PROVISION packets. */

void MetadataNetwork::PacketHandler::provision(TrafficNetwork* network, MetadataNetwork* mdNetwork,
    NetPacketRequest* req, uint32_t peerId, uint32_t ssrc, uint32_t streamId)
{
    (void)ssrc;

    if (req == nullptr) {
        LogError(LOG_MASTER, "PEER %u provisioning request is missing packet data", peerId);
        return;
    }

    LogInfoEx(LOG_MASTER, "PEER %u provisioning request from %s:%u, streamId = %u", peerId,
        udp::Socket::address(req->address).c_str(), udp::Socket::port(req->address), streamId);
    if (!network->m_provisioningStore.enabled()) {
        LogWarning(LOG_MASTER, "PEER %u requested provisioning, but provisioning is disabled, no response", peerId);
        return;
    }
    if (peerId == 0U || streamId == 0U || req->buffer == nullptr || req->length != static_cast<int>(provisioning::REQUEST_SIZE) ||
        req->fneHeader.getSubFunction() != NET_SUBFUNC::NOP) {
        LogWarning(LOG_MASTER, "PEER %u malformed provisioning request, length = %d, subFunction = %u, streamId = %u, no response",
            peerId, req->length, req->fneHeader.getSubFunction(), streamId);
        return;
    }
    if (network->m_peerListLookup == nullptr) {
        LogError(LOG_MASTER, "PEER %u provisioning request cannot be checked, peer list is unavailable, no response", peerId);
        return;
    }

    const lookups::PeerId entry = network->m_peerListLookup->find(peerId);
    if (entry.peerDefault()) {
        LogWarning(LOG_MASTER, "PEER %u provisioning request has no matching peer-list entry, no response", peerId);
        return;
    }
    LogInfoEx(LOG_MASTER, "PEER %u provisioning request matched a peer-list entry", peerId);
    if (!network->m_peerListLookup->isPeerAllowed(peerId)) {
        LogWarning(LOG_MASTER, "PEER %u provisioning request denied by peer ACL, no response", peerId);
        return;
    }

    // match normal registration: per-peer passwords apply when peer ACL enforcement is enabled
    std::string password = network->m_password;
    if (network->m_peerListLookup->getACL() && !entry.peerPassword().empty())
        password = entry.peerPassword();

    // decode the provisioning request using the appropriate password
    provisioning::Request request;
    if (!provisioning::Provisioning::decodeRequest(req->buffer, req->length, password, static_cast<uint32_t>(std::time(nullptr)), request)) {
        LogWarning(LOG_MASTER, "PEER %u provisioning authentication or request validation failed, no response", peerId);
        return;
    }
    if (request.peerId != peerId) {
        LogWarning(LOG_MASTER, "PEER %u provisioning identity mismatch, requestPeerId = %u, no response", peerId, request.peerId);
        return;
    }
    LogInfoEx(LOG_MASTER, "PEER %u provisioning request authenticated, peerType = %u", peerId, static_cast<uint8_t>(request.type));

    // prepare the response bundle for the provisioning request
    provisioning::Bundle response;
    std::string error;
    if (!network->m_provisioningStore.load(peerId, request.type, response, error)) {
        response.peerId = peerId;
        response.type = request.type;
        response.status = error.empty() ? provisioning::Status::UNASSIGNED : provisioning::Status::UNAVAILABLE;
        if (error.empty())
            LogWarning(LOG_MASTER, "PEER %u has no matching provisioning configuration", peerId);
        else
            LogError(LOG_MASTER, "PEER %u provisioning configuration load failed: %s", peerId, error.c_str());
    } else {
        LogInfoEx(LOG_MASTER, "PEER %u provisioning configuration loaded, YAML = %u bytes, identifier table = %u bytes", peerId,
            static_cast<uint32_t>(response.configuration.size()), static_cast<uint32_t>(response.identifierTable.size()));
    }

    // clear the configuration and identifier table if the response is not a valid bundle
    if (response.status != provisioning::Status::BUNDLE) {
        response.configuration.clear();
        response.identifierTable.clear();
    }

    // encode the response bundle and send it to the peer
    UInt8Array data;
    size_t length = 0U;
    PacketBuffer packets(true, "Peer Provisioning");
    if (!provisioning::Provisioning::encodeBundle(response, request.nonce, password, data, length) || !packets.encode(data.get(), length)) {
        LogError(LOG_MASTER, "PEER %u provisioning response encoding failed", peerId);
        return;
    }

    // send in block order, including legacy block zero first; the peer can still reassemble reordered traffic
    for (uint32_t i = 0U; i < packets.fragments.size(); ++i) {
        auto fragment = packets.fragments.find(static_cast<uint16_t>(i));
        if (fragment == packets.fragments.end() || fragment->second == nullptr) {
            LogError(LOG_MASTER, "PEER %u provisioning response is missing fragment %u, streamId = %u", peerId, i, streamId);
            return;
        }

        if (!mdNetwork->m_frameQueue->write(fragment->second->data, FRAG_SIZE, streamId, peerId, network->m_peerId, { NET_FUNC::PROVISION, NET_SUBFUNC::NOP }, RTP_END_OF_CALL_SEQ, req->address, req->addrLen)) {
            LogError(LOG_MASTER, "PEER %u provisioning response send failed at fragment %u, streamId = %u", peerId, i, streamId);
            return;
        }

        Thread::sleep(1U);
    }

    LogInfoEx(LOG_MASTER, "PEER %u provisioning response sent, status = %u, blocks = %u, streamId = %u", peerId,
        static_cast<uint8_t>(response.status), static_cast<uint32_t>(packets.fragments.size()), streamId);
}

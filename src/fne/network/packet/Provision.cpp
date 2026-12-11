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

    // check if provisioning is enabled and the request is valid
    if (!mdNetwork->m_provisioningStore.enabled() || peerId == 0U || streamId == 0U || req->length != static_cast<int>(provisioning::REQUEST_SIZE) || 
        req->fneHeader.getSubFunction() != NET_SUBFUNC::NOP)
        return;

    const lookups::PeerId entry = network->m_peerListLookup->find(peerId);

    // an explicit publication is the provisioning authorization; unknown/denied peers never qualify
    if (entry.peerDefault() || !network->m_peerListLookup->isPeerAllowed(peerId))
        return;

    // match normal registration: per-peer passwords apply when peer ACL enforcement is enabled
    std::string password = network->m_password;
    if (network->m_peerListLookup->getACL() && !entry.peerPassword().empty())
        password = entry.peerPassword();

    // decode the provisioning request using the appropriate password
    provisioning::Request request;
    if (!provisioning::Provisioning::decodeRequest(req->buffer, req->length, password, static_cast<uint32_t>(std::time(nullptr)), request) || 
        request.peerId != peerId)
        return;
    
    // prepare the response bundle for the provisioning request
    provisioning::Bundle response;
    std::string error;
    if (!mdNetwork->m_provisioningStore.load(peerId, response, error)) {
        response.peerId = peerId;
        response.type = request.type;
        response.status = error.empty() ? provisioning::Status::UNASSIGNED : provisioning::Status::UNAVAILABLE;
    } else if (response.type != request.type) {
        response.type = request.type;
        response.status = provisioning::Status::INCOMPATIBLE;
    } else if (request.revision != 0U && request.revision == response.revision) {
        response.status = provisioning::Status::UNCHANGED;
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
        if (fragment == packets.fragments.end() || fragment->second == nullptr)
            return;

        if (!mdNetwork->m_frameQueue->write(fragment->second->data, FRAG_SIZE, streamId, peerId, network->m_peerId, { NET_FUNC::PROVISION, NET_SUBFUNC::NOP }, RTP_END_OF_CALL_SEQ, req->address, req->addrLen))
            return;

        Thread::sleep(1U);
    }
}

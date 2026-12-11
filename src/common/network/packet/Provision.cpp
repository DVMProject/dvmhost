// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Digital Voice Modem - Common Library
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Bryan Biedenkapp, N2PLL
 * 
 */
#include "Defines.h"
#include "network/Network.h"

using namespace network;

// ---------------------------------------------------------------------------
//  Public Class Members
// ---------------------------------------------------------------------------

/* Consumes only the current challenge-bound response, without applying configuration or writing files. */

bool Network::PacketHandler::provision(Network* network, uint32_t peerId, uint32_t streamId, uint64_t now,
    const frame::RTPFNEHeader& fneHeader, const frame::RTPHeader& rtpHeader, const uint8_t* buffer, int length)
{
    (void)now;
    (void)rtpHeader;

    // ignore non-NOP subfunctions or if there is no pending provisioning for this peer and stream
    if (fneHeader.getSubFunction() != NET_SUBFUNC::NOP || !network->hasPendingProvisioning() ||
        peerId != network->m_peerId || streamId != network->m_provisioningStreamId)
        return true;

    // validate fragment length
    if (buffer == nullptr || length != static_cast<int>(FRAG_SIZE)) {
        network->completeProvisioning(provisioning::Bundle(), "Invalid provisioning fragment length");
        return true;
    }

    uint8_t* decoded = nullptr;
    uint32_t decodedLength = 0U;
    const bool complete = network->m_provisioningPkt.decode(buffer, &decoded, &decodedLength);
    UInt8Array owner(decoded);
    if (!complete)
        return true;

    // decode the provisioning bundle using the provided nonce and password
    provisioning::Bundle response;
    const provisioning::Request& request = network->m_provisioningRequest;
    if (!provisioning::Provisioning::decodeBundle(owner.get(), decodedLength, request.nonce, network->m_password, response) ||
        response.peerId != request.peerId || response.type != request.type ||
        (response.status == provisioning::Status::UNCHANGED && (request.revision == 0U || response.revision != request.revision))) {
        network->completeProvisioning(provisioning::Bundle(), "Invalid provisioning response");
        return true;
    }

    // validate the provisioning bundle if the status indicates a new bundle is present
    std::string error;
    if (response.status == provisioning::Status::BUNDLE && !provisioning::Provisioning::validate(response, error)) {
        network->completeProvisioning(provisioning::Bundle(), error);
        return true;
    }

    network->completeProvisioning(response, "");

    return true;
}

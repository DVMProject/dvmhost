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

#include <openssl/rand.h>
#include <ctime>

// ---------------------------------------------------------------------------
//  Public Class Members
// ---------------------------------------------------------------------------

/* Sends an explicit transaction without requiring operational metadata or a registered peer session. */

bool Network::writeProvisioningRequest(provisioning::PeerType type, uint32_t revision, uint32_t timeoutMs)
{
    if (!m_enabled || hasPendingProvisioning() ||
        (m_status != NET_STAT_WAITING_CONNECT && m_status != NET_STAT_RUNNING) ||
        timeoutMs == 0U || timeoutMs > 120000U || m_port == 65535U)
        return false;

    provisioning::Request request;
    request.peerId = m_peerId;
    request.type = type;
    request.revision = revision;
    request.timestamp = static_cast<uint32_t>(std::time(nullptr));
    uint32_t streamId = 0U;
    if (RAND_bytes(request.nonce.data(), request.nonce.size()) != 1 ||
        RAND_bytes(reinterpret_cast<uint8_t*>(&streamId), sizeof(streamId)) != 1 || streamId == 0U)
        return false;

    // encode the provisioning request into the wire format using the password
    uint8_t packet[provisioning::REQUEST_SIZE] = {};
    if (!provisioning::Provisioning::encodeRequest(request, m_password, packet, sizeof(packet)))
        return false;

    sockaddr_storage metadataAddress {};
    uint32_t addressLength = 0U;
    if (udp::Socket::lookup(udp::Socket::address(m_addr), static_cast<uint16_t>(m_port + 1U), metadataAddress, addressLength) != 0)
        return false;

    // open the socket if it is not already open and set the receive buffer size
    if (m_status == NET_STAT_WAITING_CONNECT) {
        if (!m_socket->open(m_addr.ss_family))
            return false;

        m_socket->recvBufSize(262144U);
    }

    // write the provisioning request to the frame queue with the generated stream ID and metadata address
    if (!m_frameQueue->write(packet, sizeof(packet), streamId, m_peerId, m_peerId, { NET_FUNC::PROVISION, NET_SUBFUNC::NOP }, RTP_END_OF_CALL_SEQ, metadataAddress, addressLength))
        return false;

    m_provisioningPkt.clear();
    m_provisioningRequest = request;
    m_provisioningAddress = metadataAddress;
    m_provisioningRemainingMs = timeoutMs;
    m_provisioningStreamId = streamId;

    return true;
}

/* Invalidates buffered fragments and the challenge before a transaction can be reused. */

void Network::cancelProvisioning()
{
    m_provisioningPkt.clear();
    m_provisioningRequest = provisioning::Request();
    m_provisioningStreamId = 0U;
    m_provisioningRemainingMs = 0U;
    m_provisioningAddress = sockaddr_storage {};
}

// ---------------------------------------------------------------------------
//  Private Class Members
// ---------------------------------------------------------------------------

/* Releases transaction state before invoking application code, permitting a subsequent request. */

void Network::completeProvisioning(const provisioning::Bundle& bundle, const std::string& error)
{
    const auto callback = m_provisioningResponseCallback;

    cancelProvisioning();

    if (callback)
        callback(bundle, error);
}

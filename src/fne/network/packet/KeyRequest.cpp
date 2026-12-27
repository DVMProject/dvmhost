// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Converged FNE Software
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2023-2026 Bryan Biedenkapp, N2PLL
 *
 */
#include "fne/Defines.h"
#include "common/p25/kmm/KMMModifyKey.h"
#include "common/Log.h"
#include "network/TrafficNetwork.h"
#include "HostFNE.h"

#include <algorithm>

using namespace network;

// ---------------------------------------------------------------------------
//  Public Class Members
// ---------------------------------------------------------------------------

/* Handles single and batched TEK requests with the same peer and RID policy. */

void TrafficNetwork::PacketHandler::keyRequest(TrafficNetwork* network,
    NetPacketRequest* req, uint32_t peerId, uint32_t ssrc, uint32_t streamId, uint64_t now)
{
    using namespace p25::defines;
    using namespace p25::kmm;

    TrafficNetwork::PeerConnectionPtr connection = network->findPeer(peerId);
    if (peerId == 0U || connection == nullptr)
        return;

    if (!connection->connected() || connection->address() != udp::Socket::address(req->address)) {
        network->writePeerNAK(peerId, streamId, TAG_REPEATER_KEY, NET_CONN_NAK_FNE_UNAUTHORIZED);
        return;
    }

    if (network->m_peerListLookup->getACL()) {
        lookups::PeerId peerEntry = network->m_peerListLookup->find(peerId);
        if (peerEntry.peerDefault() || !peerEntry.canRequestKeys()) {
            LogError(LOG_MASTER, "PEER %u (%s) requested enc. key but is not allowed, no response", peerId, connection->identWithQualifier().c_str());
            return;
        }
    }

    const bool multi = req->fneHeader.getFunction() == NET_FUNC::MULTI_KEY_REQ;
    if (req->buffer == nullptr || req->length < BaseNetwork::MIN_KEY_KMM_LENGTH ||
        (multi && (req->fneHeader.getSubFunction() != NET_SUBFUNC::NOP ||
            !BaseNetwork::validMultiKeyPacket(req->fneHeader.getFunction(), req->buffer, req->length)))) {
        network->writePeerNAK(peerId, streamId, TAG_KMM, NET_CONN_NAK_ILLEGAL_PACKET);
        return;
    }

    KMMModifyKey request;
    const uint8_t* kmm = req->buffer + BaseNetwork::KMM_PREFIX_LENGTH;
    if (kmm[0U] != KMM_MessageType::MODIFY_KEY_CMD || !request.decode(kmm)) {
        LogWarning(LOG_MASTER, "PEER %u (%s), invalid KMM key request", peerId, connection->identWithQualifier().c_str());
        return;
    }

    const uint32_t rid = request.getSrcLLId();
    const uint8_t algId = request.getAlgId();
    if (algId == 0U || (!multi && request.getKId() == 0U))
        return;

    std::vector<KeyItem> requested;
    if (multi) {
        requested = request.getKeysetItem().keys();
        LogInfoEx(LOG_MASTER, "PEER %u (%s) MULTI_KEY_REQ, count = %zu", peerId,
            connection->identWithQualifier().c_str(), requested.size());
    }
    else {
        // Legacy KEY_REQ carries the sole KID in the command rather than the keyset.
        KeyItem key;
        key.kId(request.getKId());
        requested.push_back(key);
    }

    std::vector<uint16_t> allowedKIds;
    if (rid > 0U) {
        lookups::RadioId ridEntry = network->m_ridLookup->find(rid);
        if (ridEntry.radioDefault() || !ridEntry.radioEnabled() || !ridEntry.canRequestKeys()) {
            const char* reason = ridEntry.radioDefault() ? "has no key policy entry" :
                (!ridEntry.radioEnabled() ? "is disabled" : "cannot request keys");
            LogError(LOG_MASTER, "PEER %u (%s) requested enc. key but RID %u %s, no response",
                peerId, connection->identWithQualifier().c_str(), rid, reason);
            return;
        }
        allowedKIds = ridEntry.allowedKIds();
    }
    else if (!network->m_kmfAllowRID0 && connection->peerClass() != PEER_CONN_CLASS_NEIGHBOR) {
        LogError(LOG_MASTER, "PEER %u (%s) requested enc. key with RID 0 but such requests are not allowed, no response",
            peerId, connection->identWithQualifier().c_str());
        return;
    }

    // A KMM keyset has one key length. Do not include denied or locally resolved KIDs upstream.
    std::map<uint8_t, KeysetItem> local;
    std::vector<KeyItem> pending;
    for (const auto& entry : requested) {
        const uint16_t kid = entry.kId();
        if (!allowedKIds.empty() && std::find(allowedKIds.begin(), allowedKIds.end(), kid) == allowedKIds.end()) {
            LogError(LOG_MASTER, "PEER %u (%s) requested enc. key kID = $%04X but RID %u is not permitted for that key, no response",
                peerId, connection->identWithQualifier().c_str(), kid, rid);
            continue;
        }

        LogInfoEx(LOG_MASTER, "PEER %u (%s) requested enc. key, algId = $%02X, kID = $%04X",
            peerId, connection->identWithQualifier().c_str(), algId, kid);
        ::EKCKeyItem item = network->m_cryptoLookup->find(kid);
        if (item.isInvalid() || item.algId() != algId) {
            pending.push_back(entry);
            continue;
        }

        uint8_t material[P25DEF::MAX_ENC_KEY_LENGTH_BYTES] = {};
        const uint8_t length = item.getKey(material);
        if (length == 0U)
            continue;

        KeyItem key;
        key.keyFormat(KMM_KEY_FORMAT_TEK);
        key.kId(kid);
        key.sln(static_cast<uint16_t>(item.sln()));
        key.setKey(material, length);

        KeysetItem& ks = local[length];
        ks.algId(algId);
        ks.keyLength(length);
        ks.push_back(key);
    }

    for (const auto& entry : local)
        network->writeTEKResponse(connection, entry.second, false, multi);

    if (pending.empty())
        return;

    if (multi) {
        KeysetItem keyset;
        keyset.algId(algId);
        keyset.keys(pending);
        request.setKeysetItem(keyset);
    }

    bool queued = false;
    for (auto& peer : network->m_host->m_peerNetworks) {
        PeerNetwork* upstream = peer.second;
        if (upstream == nullptr || !upstream->isEnabled() || !upstream->isReplica())
            continue;

        // Register before sending, once per session even if several masters can reply.
        if (!queued) {
            for (const auto& key : pending) {
                if (!network->queueReplicaTEKRequest(connection, algId, key.kId(), multi))
                    return;
            }
            queued = true;
        }

        if (!multi) {
            upstream->writeMaster({ NET_FUNC::KEY_REQ, NET_SUBFUNC::NOP },
                req->buffer, req->length, RTP_END_OF_CALL_SEQ, 0U, false);
        }
        else {
            const uint32_t length = BaseNetwork::KMM_PREFIX_LENGTH + request.fullLength();
            DECLARE_UINT8_ARRAY(payload, length);
            request.encode(payload + BaseNetwork::KMM_PREFIX_LENGTH);
            upstream->writeMaster({ NET_FUNC::MULTI_KEY_REQ, NET_SUBFUNC::NOP },
                payload, length, RTP_END_OF_CALL_SEQ, 0U, false);
        }
    }

    if (!queued) {
        LogError(LOG_MASTER, "PEER %u (%s) no local key or replica master for %zu requested key(s), algId = $%02X",
            peerId, connection->identWithQualifier().c_str(), pending.size(), algId);
    }
}

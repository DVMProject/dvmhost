// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Digital Voice Modem - Common Library
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2023,2024,2025 Bryan Biedenkapp, N2PLL
 *
 */
#include "Defines.h"
#include "edac/CRC.h"
#include "network/BaseNetwork.h"
#include "network/FrameQueue.h"
#include "network/RTPHeader.h"
#include "network/RTPExtensionHeader.h"
#include "network/RTPFNEHeader.h"
#include "Clock.h"
#include "Log.h"
#include "Utils.h"

using namespace network;
using namespace network::frame;

#include <cassert>
#include <cstring>

// ---------------------------------------------------------------------------
//  Static Class Members
// ---------------------------------------------------------------------------

std::mutex FrameQueue::s_timestampMtx;
std::unordered_map<uint32_t, uint32_t> FrameQueue::s_streamTimestamps;

// ---------------------------------------------------------------------------
//  Public Class Members
// ---------------------------------------------------------------------------

/* Initializes a new instance of the FrameQueue class. */

FrameQueue::FrameQueue(udp::Socket* socket, uint32_t peerId, bool debug) : RawFrameQueue(socket, debug),
    m_peerId(peerId)
{
    assert(peerId < 999999999U);
}

/* Read message from the received UDP packet. */

UInt8Array FrameQueue::read(int& messageLength, sockaddr_storage& address, uint32_t& addrLen,
    RTPHeader* rtpHeader, RTPFNEHeader* fneHeader)
{
    RTPHeader _rtpHeader = RTPHeader();
    RTPFNEHeader _fneHeader = RTPFNEHeader();

    messageLength = -1;

    // read message from socket
    uint8_t buffer[DATA_PACKET_LENGTH];
    ::memset(buffer, 0x00U, DATA_PACKET_LENGTH);
    int length = m_socket->read(buffer, DATA_PACKET_LENGTH, address, addrLen);
    if (length < 0) {
        if (m_failedReadCnt <= MAX_FAILED_READ_CNT_LOGGING)
            LogError(LOG_NET, "Failed reading data from the network, failedCnt = %u", m_failedReadCnt);
        else {
            if (m_failedReadCnt == MAX_FAILED_READ_CNT_LOGGING + 1U)
                LogError(LOG_NET, "Failed reading data from the network -- exceeded 5 read errors, probable connection issue, silencing further errors");
        }
        m_failedReadCnt++;
        return nullptr;
    }

    if (length > 0) {
        if (m_debug)
            Utils::dump(1U, "FrameQueue::read(), Network Packet", buffer, length);

        m_failedReadCnt = 0U;

        if (length < RTP_HEADER_LENGTH_BYTES + RTP_EXTENSION_HEADER_LENGTH_BYTES) {
            LogError(LOG_NET, "FrameQueue::read(), message received from network is malformed! %u bytes != %u bytes", 
                RTP_HEADER_LENGTH_BYTES + RTP_EXTENSION_HEADER_LENGTH_BYTES, length);
            return nullptr;
        }

        // decode RTP header
        if (!_rtpHeader.decode(buffer)) {
            LogError(LOG_NET, "FrameQueue::read(), invalid RTP packet received from network");
            return nullptr;
        }

        // ensure the RTP header has extension header (otherwise abort)
        if (!_rtpHeader.getExtension()) {
            LogError(LOG_NET, "FrameQueue::read(), invalid RTP header received from network");
            return nullptr;
        }

        // ensure payload type is correct
        if ((_rtpHeader.getPayloadType() != DVM_RTP_PAYLOAD_TYPE) &&
            (_rtpHeader.getPayloadType() != (DVM_RTP_PAYLOAD_TYPE + 1U))) {
            LogError(LOG_NET, "FrameQueue::read(), invalid RTP payload type received from network");
            return nullptr;
        }

        if (rtpHeader != nullptr) {
            *rtpHeader = _rtpHeader;
        }

        // FNE header and declared payload must fit the received datagram before copying
        const int headerLength = RTP_HEADER_LENGTH_BYTES + RTP_EXTENSION_HEADER_LENGTH_BYTES + RTP_FNE_HEADER_LENGTH_BYTES;
        if (length < headerLength) {
            LogError(LOG_NET, "FrameQueue::read(), truncated FNE header");
            return nullptr;
        }

        // decode FNE RTP header
        if (!_fneHeader.decode(buffer + RTP_HEADER_LENGTH_BYTES)) {
            LogError(LOG_NET, "FrameQueue::read(), invalid RTP packet received from network");
            return nullptr;
        }

        if (_fneHeader.getMessageLength() == 0U || _fneHeader.getMessageLength() > static_cast<uint32_t>(length - headerLength)) {
            LogError(LOG_NET, "FrameQueue::read(), invalid FNE packet length received from network");
            return nullptr;
        }

        if (fneHeader != nullptr) {
            *fneHeader = _fneHeader;
        }

        // copy message
        messageLength = _fneHeader.getMessageLength();
        UInt8Array message = std::unique_ptr<uint8_t[]>(new uint8_t[messageLength]);
        ::memcpy(message.get(), buffer + (RTP_HEADER_LENGTH_BYTES + RTP_EXTENSION_HEADER_LENGTH_BYTES + RTP_FNE_HEADER_LENGTH_BYTES), messageLength);

        uint16_t calc = edac::CRC::createCRC16(message.get(), messageLength * 8U);
        if (calc != _fneHeader.getCRC()) {
            LogError(LOG_NET, "FrameQueue::read(), failed CRC CCITT-162 check");
            messageLength = -1;
            return nullptr;
        }

        // LogDebug(LOG_NET, "message buffer, addr %p len %u", message.get(), messageLength);
        return message;
    }

    return nullptr;
}

/* Write message to the UDP socket. */

bool FrameQueue::write(const uint8_t* message, uint32_t length, uint32_t streamId, uint32_t peerId,
    uint32_t ssrc, OpcodePair opcode, uint16_t rtpSeq, sockaddr_storage& addr, uint32_t addrLen)
{
    if (message == nullptr) {
        LogError(LOG_NET, "FrameQueue::write(), message is null");
        return false;
    }
    if (length == 0U) {
        LogError(LOG_NET, "FrameQueue::write(), message length is zero");
        return false;
    }

    uint32_t bufferLen = 0U;
    uint8_t* buffer = generateMessage(message, length, streamId, peerId, ssrc, opcode, rtpSeq, &bufferLen);

    // bryanb: this is really a developer warning not a end-user warning, there's nothing the end-users can do about
    //  this message
    if (bufferLen > (DATA_PACKET_LENGTH - OVERSIZED_PACKET_WARN)) {
        LogWarning(LOG_NET, "FrameQueue::write(), WARN: packet length is possibly oversized, possible data truncation - BUGBUG, peerId = %u, func = $%02X, subfunc = $%02X, address = %s, port = %u, bufferLen = %u", 
            peerId, opcode.first, opcode.second, udp::Socket::address(addr).c_str(), udp::Socket::port(addr), bufferLen);
    }

    if (bufferLen > DATA_PACKET_LENGTH) {
        LogError(LOG_NET, "FrameQueue::write(), packet length is oversized, data truncation - BUGBUG, peerId = %u, func = $%02X, subfunc = $%02X, address = %s, port = %u, bufferLen = %u", 
            peerId, opcode.first, opcode.second, udp::Socket::address(addr).c_str(), udp::Socket::port(addr), bufferLen);
    }

    bool ret = true;
    if (!m_socket->write(buffer, bufferLen, addr, addrLen)) {
        // LogError(LOG_NET, "Failed writing data to the network");
        ret = false;
    }

    delete[] buffer;
    return ret;
}

/* Cache message to frame queue. */

void FrameQueue::enqueueMessage(udp::BufferQueue* queue, const uint8_t* message, uint32_t length, uint32_t streamId, 
    uint32_t peerId, OpcodePair opcode, uint16_t rtpSeq, sockaddr_storage& addr, uint32_t addrLen)
{
    enqueueMessage(queue, message, length, streamId, peerId, peerId, opcode, rtpSeq, addr, addrLen);
}

/* Cache message to frame queue. */

void FrameQueue::enqueueMessage(udp::BufferQueue* queue, const uint8_t* message, uint32_t length, uint32_t streamId, 
    uint32_t peerId, uint32_t ssrc, OpcodePair opcode, uint16_t rtpSeq, sockaddr_storage& addr, uint32_t addrLen)
{
    if (queue == nullptr) {
        LogError(LOG_NET, "FrameQueue::enqueueMessage(), queue is null");
        return;
    }
    if (message == nullptr) {
        LogError(LOG_NET, "FrameQueue::enqueueMessage(), message is null");
        return;
    }
    if (length == 0U) {
        LogError(LOG_NET, "FrameQueue::enqueueMessage(), message length is zero");
        return;
    }

    uint32_t bufferLen = 0U;
    uint8_t* buffer = generateMessage(message, length, streamId, peerId, ssrc, opcode, rtpSeq, &bufferLen);

    // bryanb: this is really a developer warning not a end-user warning, there's nothing the end-users can do about
    //  this message
    if (bufferLen > (DATA_PACKET_LENGTH - OVERSIZED_PACKET_WARN)) {
        LogWarning(LOG_NET, "FrameQueue::enqueueMessage(), WARN: packet length is possibly oversized, possible data truncation - BUGBUG, peerId = %u, func = $%02X, subfunc = $%02X, address = %s, port = %u, bufferLen = %u", 
            peerId, opcode.first, opcode.second, udp::Socket::address(addr).c_str(), udp::Socket::port(addr), bufferLen);
    }

    if (bufferLen > DATA_PACKET_LENGTH) {
        LogError(LOG_NET, "FrameQueue::enqueueMessage(), packet length is oversized, data truncation - BUGBUG, peerId = %u, func = $%02X, subfunc = $%02X, address = %s, port = %u, bufferLen = %u", 
            peerId, opcode.first, opcode.second, udp::Socket::address(addr).c_str(), udp::Socket::port(addr), bufferLen);
    }

    udp::UDPDatagram *dgram = new udp::UDPDatagram;
    dgram->buffer = buffer;
    dgram->length = bufferLen;
    dgram->address = addr;
    dgram->addrLen = addrLen;

    queue->push(dgram);
}

/* Helper method to clear any tracked stream timestamps. */

void FrameQueue::clearTimestamps()
{
    std::lock_guard<std::mutex> lock(s_timestampMtx);
    s_streamTimestamps.clear();
}

// ---------------------------------------------------------------------------
//  Private Class Members
// ---------------------------------------------------------------------------

/* Search for a timestamp entry by stream ID. */

uint32_t FrameQueue::findTimestamp(uint32_t streamId)
{
    std::lock_guard<std::mutex> lock(s_timestampMtx);
    auto it = s_streamTimestamps.find(streamId);
    if (it != s_streamTimestamps.end()) {
        return it->second;
    }

    return INVALID_TS;
}

/* Insert/update a timestamp for a stream ID. */

void FrameQueue::setTimestamp(uint32_t streamId, uint32_t timestamp)
{
    std::lock_guard<std::mutex> lock(s_timestampMtx);
    if (streamId == 0U || timestamp == INVALID_TS) {
        LogError(LOG_NET, "FrameQueue::setTimestamp(), invalid streamId or timestamp");
        return;
    }

    s_streamTimestamps[streamId] = timestamp;
}

/* Erase a timestamp for a stream ID. */

void FrameQueue::eraseTimestamp(uint32_t streamId)
{
    std::lock_guard<std::mutex> lock(s_timestampMtx);
    s_streamTimestamps.erase(streamId);
}

/* Generate RTP message for the frame queue. */

uint8_t* FrameQueue::generateMessage(const uint8_t* message, uint32_t length, uint32_t streamId, uint32_t peerId,
    uint32_t ssrc, OpcodePair opcode, uint16_t rtpSeq, uint32_t* outBufferLen)
{
    if (message == nullptr) {
        LogError(LOG_NET, "FrameQueue::generateMessage(), message is null");
        return nullptr;
    }
    if (length == 0U) {
        LogError(LOG_NET, "FrameQueue::generateMessage(), message length is zero");
        return nullptr;
    }

    uint32_t timestamp = INVALID_TS;
    if (streamId != 0U) {
        auto entry = findTimestamp(streamId);
        if (entry != INVALID_TS) {
            timestamp = entry;
        }

        if (timestamp != INVALID_TS) {
            uint32_t prevTimestamp = timestamp;
            timestamp += (RTP_GENERIC_CLOCK_RATE / 133);
            if (m_debug)
                LogDebugEx(LOG_NET, "FrameQueue::generateMessage()", "RTP streamId = %u, previous TS = %u, TS = %u, rtpSeq = %u", streamId, prevTimestamp, timestamp, rtpSeq);
            setTimestamp(streamId, timestamp);
        }
    }

    uint32_t bufferLen = RTP_HEADER_LENGTH_BYTES + RTP_EXTENSION_HEADER_LENGTH_BYTES + RTP_FNE_HEADER_LENGTH_BYTES + length;
    uint8_t* buffer = new uint8_t[bufferLen];

    RTPHeader header = RTPHeader();
    header.setExtension(true);

    header.setPayloadType(DVM_RTP_PAYLOAD_TYPE);
    header.setTimestamp(timestamp);
    header.setSequence(rtpSeq);
    header.setSSRC(ssrc);

    if (streamId != 0U && timestamp == INVALID_TS && rtpSeq != RTP_END_OF_CALL_SEQ) {
        if (m_debug)
            LogDebugEx(LOG_NET, "FrameQueue::generateMessage()", "RTP streamId = %u, initial TS = %u, rtpSeq = %u", streamId, header.getTimestamp(), rtpSeq);

        timestamp = (uint32_t)system_clock::ntp::now();
        header.setTimestamp(timestamp);

        setTimestamp(streamId, timestamp);
    }

    header.encode(buffer);

    if (streamId != 0U && rtpSeq == RTP_END_OF_CALL_SEQ) {
        auto entry = findTimestamp(streamId);
        if (entry != INVALID_TS) {
            if (m_debug)
                LogDebugEx(LOG_NET, "FrameQueue::generateMessage()", "RTP streamId = %u, rtpSeq = %u", streamId, rtpSeq);
            eraseTimestamp(streamId);
        }
    }

    RTPFNEHeader fneHeader = RTPFNEHeader();
    fneHeader.setCRC(edac::CRC::createCRC16(message, length * 8U));
    fneHeader.setStreamId(streamId);
    fneHeader.setPeerId(peerId);
    fneHeader.setMessageLength(length);

    fneHeader.setFunction(opcode.first);
    fneHeader.setSubFunction(opcode.second);

    fneHeader.encode(buffer + RTP_HEADER_LENGTH_BYTES);

    ::memcpy(buffer + RTP_HEADER_LENGTH_BYTES + RTP_EXTENSION_HEADER_LENGTH_BYTES + RTP_FNE_HEADER_LENGTH_BYTES, message, length);

    if (m_debug)
        Utils::dump(1U, "FrameQueue::generateMessage(), Buffered Message", buffer, bufferLen);

    if (outBufferLen != nullptr) {
        *outBufferLen = bufferLen;
    }

    return buffer;
}

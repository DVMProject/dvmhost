// SPDX-License-Identifier: PROPRIETARY
/*
 * Digital Voice Modem - FNE System View
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Bryan Biedenkapp, N2PLL
 *
 */
/**
 * @file ReceivedFrameQueue.h
 * @ingroup fneSysView_network
 */
#if !defined(__SYSVIEW_RECEIVED_FRAME_QUEUE_H__)
#define __SYSVIEW_RECEIVED_FRAME_QUEUE_H__

#include "common/Defines.h"
#include "common/VariableLengthArray.h"
#include "common/network/RawFrameQueue.h"

#include <cstring>
#include <deque>
#include <utility>

namespace network
{
    // ---------------------------------------------------------------------------
    //  Constants
    // ---------------------------------------------------------------------------

    /** @brief Maximum retained frames per SysView protocol receive queue. */
    const uint32_t SYSVIEW_MAX_RECEIVED_FRAMES = 128U;

    // ---------------------------------------------------------------------------
    //  Class Declaration
    // ---------------------------------------------------------------------------

    /**
     * @brief Bounded, single-thread receive queue retaining each frame's origin.
     * @ingroup fneSysView_network
     */
    class ReceivedFrameQueue {
    private:
        /**
         * @brief Owns a received payload and its inseparable transport metadata.
         * @ingroup fneSysView_network
         */
        struct Frame {
            UInt8Array data;             //!< Owned payload bytes.
            uint32_t length;            //!< Payload length in bytes.
            uint32_t streamId;          //!< Stream ID from this frame's FNE header.
            uint32_t peerId;            //!< Forwarded SSRC; zero means unknown.
        };

        std::deque<Frame> m_frames;     //!< FIFO; used only by the network processing thread.

    public:
        /**
         * @brief Copies one frame unless the queue is full or the payload is invalid.
         * @param[in] data Payload valid for at least length bytes during this call.
         * @param length Payload length, between 1 and DATA_PACKET_LENGTH bytes.
         * @param streamId Frame stream ID.
         * @param peerId Forwarded SSRC; zero means unknown.
         * @returns bool True if queued; false leaves existing records intact.
         */
        bool enqueue(const uint8_t* data, uint32_t length, uint32_t streamId, uint32_t peerId)
        {
            if (data == nullptr || length == 0U || length > DATA_PACKET_LENGTH || m_frames.size() >= SYSVIEW_MAX_RECEIVED_FRAMES)
                return false;

            UInt8Array payload(new uint8_t[length]);
            ::memcpy(payload.get(), data, length);
            m_frames.push_back({std::move(payload), length, streamId, peerId});
            return true;
        }

        /**
         * @brief Removes the oldest payload together with its transport metadata.
         * @param[out] received True when a frame was read.
         * @param[out] length Payload length in bytes; zero when empty.
         * @param[out] streamId Frame stream ID; zero when empty.
         * @param[out] peerId Forwarded SSRC; zero when empty or unknown.
         * @returns UInt8Array Owned payload, or nullptr when empty.
         */
        UInt8Array read(bool& received, uint32_t& length, uint32_t& streamId, uint32_t& peerId)
        {
            received = false;
            length = 0U;
            streamId = 0U;
            peerId = 0U;
            if (m_frames.empty())
                return nullptr;

            Frame frame = std::move(m_frames.front());
            m_frames.pop_front();
            received = true;
            length = frame.length;
            streamId = frame.streamId;
            peerId = frame.peerId;
            return std::move(frame.data);
        }
    };
} // namespace network

#endif // __SYSVIEW_RECEIVED_FRAME_QUEUE_H__

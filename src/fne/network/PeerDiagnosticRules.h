// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Converged FNE Software
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Bryan Biedenkapp, N2PLL
 * 
 */
/**
 * @file PeerDiagnosticRules.h
 * @brief Temporary suppression of received peer diagnostic transfers.
 * @ingroup fne_network
 */
#if !defined(__PEER_DIAGNOSTIC_RULES_H__)
#define __PEER_DIAGNOSTIC_RULES_H__

#include <chrono>
#include <cstdint>
#include <mutex>
#include <vector>

namespace network
{
    // ---------------------------------------------------------------------------
    //  Class Declaration
    // ---------------------------------------------------------------------------

    /**
     * @brief Owns bounded, non-overlapping diagnostic suppression ranges for peer IDs.
     * @ingroup fne_network
     */
    class PeerDiagnosticRules {
    public:
        /**
         * @brief One inclusive range and its monotonic expiration time.
         * @ingroup fne_network
         */
        struct Rule {
            uint32_t first;                                //!< First peer ID, inclusive.
            uint32_t last;                                 //!< Last peer ID, inclusive.
            std::chrono::steady_clock::time_point expires; //!< Monotonic deadline.
        };

        /**
         * @brief Replaces suppression within a range; zero duration resumes logging.
         * @param first First peer ID (1 through 999999998).
         * @param last Last peer ID, inclusive and at least first.
         * @param seconds Duration in seconds, 1 through 86400; zero resumes.
         * @param now Monotonic time used for expiration.
         * @returns True on success; false on invalid input or rule capacity exceeded.
         */
        bool update(uint32_t first, uint32_t last, uint32_t seconds,
            std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now())
        {
            // validate peer ID range and duration before updating rules
            if (first == 0U || last < first || last >= 999999999U || seconds > 86400U)
                return false;

            // build the replacement rules, preserving unaffected ranges and splitting overlaps
            std::lock_guard<std::mutex> lock(m_mutex);
            std::vector<Rule> next;
            for (const auto& rule : m_rules) {
                if (rule.expires <= now)
                    continue;

                if (rule.last < first || rule.first > last) {
                    next.push_back(rule);
                    continue;
                }

                if (rule.first < first)
                    next.push_back({ rule.first, first - 1U, rule.expires });

                if (rule.last > last)
                    next.push_back({ last + 1U, rule.last, rule.expires });
            }

            // add the replacement range only when suppression is requested
            if (seconds != 0U)
                next.push_back({ first, last, now + std::chrono::seconds(seconds) });

            // bound storage even when clients repeatedly split large ranges
            if (next.size() > 1024U)
                return false;

            m_rules.swap(next);
            return true;
        }

        /**
         * @brief Checks whether a received diagnostic message should be discarded.
         * @param peerId Sending peer ID.
         * @param now Monotonic time used for expiration.
         * @returns True if an unexpired rule covers the peer.
         */
        bool silenced(uint32_t peerId,
            std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now())
        {
            // check for an unexpired rule covering the peer
            std::lock_guard<std::mutex> lock(m_mutex);
            for (const auto& rule : m_rules) {
                if (rule.expires > now && rule.first <= peerId && peerId <= rule.last)
                    return true;
            }

            return false;
        }

        /**
         * @brief Returns a snapshot of active rules, pruning expired entries.
         * @param now Monotonic time used for expiration.
         * @returns Active ranges and their deadlines.
         */
        std::vector<Rule> snapshot(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now())
        {
            // collect unexpired rules and discard expired entries
            std::lock_guard<std::mutex> lock(m_mutex);
            std::vector<Rule> active;
            for (const auto& rule : m_rules) {
                if (rule.expires > now)
                    active.push_back(rule);
            }

            m_rules = active;
            return active;
        }

    private:
        std::mutex m_mutex;
        std::vector<Rule> m_rules;
    };
} // namespace network

#endif // __PEER_DIAGNOSTIC_RULES_H__

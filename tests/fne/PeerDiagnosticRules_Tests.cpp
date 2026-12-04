// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Test Suite
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Bryan Biedenkapp, N2PLL
 * 
 */
#include "Defines.h"
#include "fne/network/PeerDiagnosticRules.h"

#include <catch2/catch_test_macros.hpp>
#include <thread>

TEST_CASE("Peer diagnostic ranges expire and resume independently", "[fne][peer-diagnostics]")
{
    network::PeerDiagnosticRules rules;
    const auto now = std::chrono::steady_clock::now();
    REQUIRE(rules.update(100U, 200U, 60U, now));
    REQUIRE_FALSE(rules.silenced(99U, now));
    REQUIRE(rules.silenced(100U, now));
    REQUIRE(rules.silenced(200U, now));
    REQUIRE_FALSE(rules.silenced(201U, now));
    REQUIRE(rules.update(120U, 150U, 0U, now));
    REQUIRE(rules.silenced(119U, now));
    REQUIRE_FALSE(rules.silenced(120U, now));
    REQUIRE_FALSE(rules.silenced(150U, now));
    REQUIRE(rules.silenced(151U, now));
    REQUIRE(rules.update(100U, 100U, 1U, now));
    REQUIRE_FALSE(rules.silenced(100U, now + std::chrono::seconds(1)));
    REQUIRE(rules.silenced(101U, now + std::chrono::seconds(1)));
    REQUIRE(rules.snapshot(now + std::chrono::seconds(60)).empty());
}

TEST_CASE("Peer diagnostic rule updates are bounded and atomic", "[fne][peer-diagnostics]")
{
    network::PeerDiagnosticRules rules;
    const auto now = std::chrono::steady_clock::now();
    REQUIRE_FALSE(rules.update(0U, 1U, 1U, now));
    REQUIRE_FALSE(rules.update(2U, 1U, 1U, now));
    REQUIRE_FALSE(rules.update(1U, 999999999U, 1U, now));
    REQUIRE_FALSE(rules.update(1U, 1U, 86401U, now));
    REQUIRE(rules.update(1U, 999999998U, 86400U, now));
    REQUIRE(rules.silenced(999999998U, now));
    REQUIRE(rules.update(1U, 999999998U, 0U, now));
    REQUIRE(rules.snapshot(now).empty());
    for (uint32_t i = 1U; i <= 1024U; ++i)
        REQUIRE(rules.update(i * 2U, i * 2U, 60U, now));
    REQUIRE_FALSE(rules.update(3000U, 3000U, 60U, now));
    REQUIRE(rules.snapshot(now).size() == 1024U);
    REQUIRE_FALSE(rules.silenced(3000U, now));
    REQUIRE(rules.update(1U, 3000U, 60U, now));
    REQUIRE(rules.snapshot(now).size() == 1U);
    REQUIRE(rules.update(1U, 3000U, 60U, now));
    REQUIRE(rules.snapshot(now).size() == 1U);
}

TEST_CASE("Peer diagnostic rule readers and writers can run concurrently", "[fne][peer-diagnostics]")
{
    network::PeerDiagnosticRules rules;
    std::thread writer([&rules]() {
        for (uint32_t i = 0U; i < 1000U; ++i)
            rules.update(10U, 20U, i % 2U);
    });
    for (uint32_t i = 0U; i < 1000U; ++i) {
        rules.silenced(15U);
        rules.snapshot();
    }
    writer.join();
    REQUIRE(rules.update(10U, 20U, 60U));
    REQUIRE(rules.silenced(15U));
}

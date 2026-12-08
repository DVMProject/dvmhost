// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Test Suite
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 DVMProject Authors
 *
 */
#include "common/lookups/RadioAliasLookup.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace {
    // ---------------------------------------------------------------------------
    //  Class Declaration
    // ---------------------------------------------------------------------------

    /**
     * @brief Owns a temporary alias file for lookup tests.
     * @ingroup lookups_rid
     */
    class AliasTestFile {
    public:
        /** @brief Creates a uniquely named temporary file path. */
        AliasTestFile() : path(std::filesystem::temp_directory_path() /
            ("dvm-alias-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".dat"))
        {
            /* stub */
        }

        /** @brief Removes the test file, including after an assertion fails. */
        ~AliasTestFile()
        {
            std::error_code error;
            std::filesystem::remove(path, error);
        }

        /**
         * @brief Replaces the file contents for an initial load or reload.
         * @param contents Alias file contents.
         */
        void write(const std::string& contents)
        {
            std::ofstream file(path);
            REQUIRE(file.is_open());
            file << contents;
            file.close();
            REQUIRE_FALSE(file.fail());
        }

        std::filesystem::path path; //!< Temporary alias file path.
    };
}

TEST_CASE("Radio alias files keep the first entry for duplicate RIDs", "[lookups][radio-alias]")
{
    AliasTestFile file;
    file.write("#1001,Comment,\n\n1001\n1001,First,\n1002,Unique,\n1001,Second,\n1001,Third,\n");
    lookups::RadioAliasLookup lookup(file.path.string(), 0U);

    REQUIRE(lookup.read());
    CHECK(lookup.find(1001U) == "First");
    CHECK(lookup.find(1002U) == "Unique");
    CHECK(lookup.table().size() == 2U);
}

TEST_CASE("Radio alias reload uses the first entry in the new file", "[lookups][radio-alias]")
{
    AliasTestFile file;
    file.write("1001,Original,\n1002,Removed,\n");
    lookups::RadioAliasLookup lookup(file.path.string(), 0U);
    REQUIRE(lookup.read());

    file.write("1001,New first,\n1001,New second,\n1003,Added,\n");
    REQUIRE(lookup.reload());
    CHECK(lookup.find(1001U) == "New first");
    CHECK(lookup.find(1002U) == "UNKNOWN");
    CHECK(lookup.find(1003U) == "Added");
    CHECK(lookup.table().size() == 2U);
}

TEST_CASE("Radio alias runtime updates still replace existing entries", "[lookups][radio-alias]")
{
    AliasTestFile file;
    file.write("1001,File alias,\n");
    lookups::RadioAliasLookup lookup(file.path.string(), 0U);
    REQUIRE(lookup.read());

    lookup.addEntry(1001U, "Live alias");
    lookup.addEntry(1002U, "New alias");
    CHECK(lookup.find(1001U) == "Live alias");
    CHECK(lookup.find(1002U) == "New alias");
}

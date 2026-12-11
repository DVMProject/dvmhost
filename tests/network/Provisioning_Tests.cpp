// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Test Suite
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Bryan Biedenkapp, N2PLL
 * 
 */
#include "common/Defines.h"
#include "common/network/Provisioning.h"
#include "common/network/PacketBuffer.h"
#include "common/network/FrameQueue.h"
#include "common/network/Network.h"
#include "fne/network/ProvisioningStore.h"
#include "fne/FNETestHooks.h"
#include "fne/HostFNE.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <openssl/hmac.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <thread>
#if defined(_WIN32)
#include <direct.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace network;
using namespace network::provisioning;

namespace
{
    /* Returns structurally valid managed host assets with no locally owned fields. */

    Bundle hostBundle(uint32_t peer = 1234U)
    {
        Bundle bundle;
        bundle.peerId = peer;
        bundle.revision = 1U;
        bundle.configuration = "system:\n    identity: managed\nnetwork:\n    remoteProvision: true\n    updateLookups: true\n";
        bundle.identifierTable = "# private host table\n0,851000000,6.25,-45,12.5\n";
        return bundle;
    }

    // ---------------------------------------------------------------------------
    //  Structure Declaration
    // ---------------------------------------------------------------------------

    /** 
     * @brief Owns an isolated repository for publication tests. 
     * @ingroup network_core 
     */
    struct Repository {
        std::string path;
        Repository()
        {
#if defined(_WIN32)
            const char* temporary = std::getenv("TEMP");
            path = std::string(temporary == nullptr ? "." : temporary) + "/dvm-provision-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
            REQUIRE(_mkdir(path.c_str()) == 0);
#else
            char pattern[] = "/tmp/dvm-provision-XXXXXX";
            const char* result = mkdtemp(pattern);
            REQUIRE(result != nullptr);
            path = result;
#endif
        }

        ~Repository()
        {
            for (uint32_t peer : { 1234U, 1235U }) {
                const std::string peerPath = path + "/" + std::to_string(peer);
                std::remove((peerPath + "/active").c_str());
                for (uint32_t revision = 1U; revision <= 4U; ++revision) {
                    const std::string revisionPath = peerPath + "/" + std::to_string(revision);
                    std::remove((revisionPath + "/manifest.yml").c_str());
                    std::remove((revisionPath + "/config.yml").c_str());
                    std::remove((revisionPath + "/iden_table.dat").c_str());
                    removeDirectory(revisionPath);
                }

                removeDirectory(peerPath);
            }

            removeDirectory(path);
        }

        /* Stages immutable files as a future external management tool would. */

        void stage(const Bundle& bundle)
        {
            const std::string peerPath = path + "/" + std::to_string(bundle.peerId);
            const std::string revisionPath = peerPath + "/" + std::to_string(bundle.revision);
            directory(peerPath);
            directory(revisionPath);
            const std::string type = bundle.type == PeerType::HOST ? "host" : (bundle.type == PeerType::BRIDGE ? "bridge" : "patch");
            write(revisionPath + "/manifest.yml", "version: 1\npeerId: " + std::to_string(bundle.peerId) + "\nrevision: " + std::to_string(bundle.revision) + "\npeerType: " + type + "\n");
            write(revisionPath + "/config.yml", bundle.configuration);
            if (bundle.type == PeerType::HOST)
                write(revisionPath + "/iden_table.dat", bundle.identifierTable);
        }

        /* Selects a fully staged revision using the management-side pointer contract. */

        void activate(uint32_t peerId, uint32_t revision)
        {
            write(path + "/" + std::to_string(peerId) + "/active", std::to_string(revision) + "\n");
        }

    private:
        static void write(const std::string& filename, const std::string& contents)
        {
            std::ofstream file(filename, std::ios::binary | std::ios::trunc);
            REQUIRE(static_cast<bool>(file));
            file << contents;
            file.close();
            REQUIRE(static_cast<bool>(file));
        }

        static void directory(const std::string& filename)
        {
#if defined(_WIN32)
            const int result = _mkdir(filename.c_str());
#else
            const int result = mkdir(filename.c_str(), 0700);
#endif
            REQUIRE((result == 0 || errno == EEXIST));
        }

        static void removeDirectory(const std::string& filename)
        {
#if defined(_WIN32)
            _rmdir(filename.c_str());
#else
            rmdir(filename.c_str());
#endif
        }
    };
}

TEST_CASE("Provisioning request has independent known wire bytes and HMAC", "[network][provisioning]")
{
    Request request;
    request.peerId = 1234U;
    request.revision = 7U;
    request.timestamp = 1700000000U;
    for (size_t i = 0U; i < request.nonce.size(); ++i)
        request.nonce[i] = i;
    std::vector<uint8_t> wire;
    REQUIRE(Provisioning::encodeRequest(request, "test-password", wire));
    uint8_t buffer[REQUEST_SIZE + 1U];
    std::fill(buffer, buffer + sizeof(buffer), 0xAAU);
    REQUIRE_FALSE(Provisioning::encodeRequest(request, "test-password", nullptr, REQUEST_SIZE));
    REQUIRE_FALSE(Provisioning::encodeRequest(request, "test-password", buffer, REQUEST_SIZE - 1U));
    REQUIRE(std::all_of(buffer, buffer + sizeof(buffer), [](uint8_t byte) { return byte == 0xAAU; }));
    REQUIRE(Provisioning::encodeRequest(request, "test-password", buffer, sizeof(buffer)));
    REQUIRE(std::equal(wire.begin(), wire.end(), buffer));
    REQUIRE(buffer[REQUEST_SIZE] == 0xAAU);
    // Calculated independently using Python struct.pack and hmac.new(..., hashlib.sha256).
    const std::string expected = "5052513101010000000004d200000007000102030405060708090a0b0c0d0e0f6553f100855db4ccae234c41894016474628f14eb53aee9d9632924ef22579e5935860dc";
    const char* digits = "0123456789abcdef";
    std::string hex;
    for (uint8_t byte : wire) {
        hex += digits[byte >> 4U];
        hex += digits[byte & 0x0FU];
    }
    REQUIRE(hex == expected);
    unsigned int length = 0U;
    uint8_t independent[32U];
    REQUIRE(HMAC(EVP_sha256(), "test-password", 13, wire.data(), 36U, independent, &length) != nullptr);
    REQUIRE(std::equal(wire.begin() + 36U, wire.end(), independent));
    Request decoded;
    REQUIRE(Provisioning::decodeRequest(wire.data(), wire.size(), "test-password", request.timestamp + 60U, decoded));
    REQUIRE(decoded.peerId == request.peerId);
    REQUIRE_FALSE(Provisioning::decodeRequest(wire.data(), wire.size(), "test-password", request.timestamp + 61U, decoded));
    REQUIRE_FALSE(Provisioning::decodeRequest(wire.data(), wire.size(), "wrong", request.timestamp, decoded));
    for (size_t i = 0U; i < wire.size(); ++i)
        REQUIRE_FALSE(Provisioning::decodeRequest(wire.data(), i, "test-password", request.timestamp, decoded));
    wire[12U] ^= 1U;
    REQUIRE_FALSE(Provisioning::decodeRequest(wire.data(), wire.size(), "test-password", request.timestamp, decoded));
}

TEST_CASE("Provisioning bundles authenticate identity assets and challenge", "[network][provisioning]")
{
    auto bundle = hostBundle();
    std::array<uint8_t, 16U> nonce {};
    nonce[0U] = 42U;
    std::vector<uint8_t> wire;
    REQUIRE(Provisioning::encodeBundle(bundle, nonce, "secret", wire));
    UInt8Array array;
    size_t arrayLength = 0U;
    REQUIRE(Provisioning::encodeBundle(bundle, nonce, "secret", array, arrayLength));
    REQUIRE(arrayLength == wire.size());
    REQUIRE(std::equal(wire.begin(), wire.end(), array.get()));
    Bundle decoded;
    REQUIRE(Provisioning::decodeBundle(wire.data(), wire.size(), nonce, "secret", decoded));
    REQUIRE(decoded.identifierTable == bundle.identifierTable);
    REQUIRE(decoded.configuration == bundle.configuration);
    for (size_t i = 0U; i < wire.size(); ++i)
        REQUIRE_FALSE(Provisioning::decodeBundle(wire.data(), i, nonce, "secret", decoded));
    REQUIRE_FALSE(Provisioning::decodeBundle(wire.data(), wire.size(), {}, "secret", decoded));
    REQUIRE_FALSE(Provisioning::decodeBundle(wire.data(), wire.size(), nonce, "wrong", decoded));
    wire[BUNDLE_HEADER_SIZE] ^= 1U;
    REQUIRE_FALSE(Provisioning::decodeBundle(wire.data(), wire.size(), nonce, "secret", decoded));
    bundle.configuration.assign(MAX_BUNDLE_SIZE, 'x');
    REQUIRE_FALSE(Provisioning::encodeBundle(bundle, nonce, "secret", wire));
    REQUIRE_FALSE(Provisioning::encodeBundle(bundle, nonce, "secret", array, arrayLength));
    REQUIRE(array == nullptr);
    REQUIRE(arrayLength == 0U);
}

TEST_CASE("Provisioning validates ownership and independent host tables", "[network][provisioning]")
{
    std::string error;
    auto bundle = hostBundle();
    REQUIRE(Provisioning::validate(bundle, error));
    SECTION("bootstrap-owned settings are rejected")
    {
        bundle.configuration += "    password: leaked\n";
        REQUIRE_FALSE(Provisioning::validate(bundle, error));
    }
    SECTION("central lookups cannot be disabled")
    {
        bundle.configuration = "system: {}\nnetwork:\n    remoteProvision: true\n    updateLookups: false\n";
        REQUIRE_FALSE(Provisioning::validate(bundle, error));
    }
    SECTION("host requires table")
    {
        bundle.identifierTable.clear();
        REQUIRE_FALSE(Provisioning::validate(bundle, error));
    }
    SECTION("duplicate identifiers rejected")
    {
        bundle.identifierTable += "0,852000000,6.25,-45,12.5\n";
        REQUIRE_FALSE(Provisioning::validate(bundle, error));
    }
    SECTION("numeric suffix and truncated rows rejected")
    {
        bundle.identifierTable = "0,851000000bad,6.25,-45,12.5\n";
        REQUIRE_FALSE(Provisioning::validate(bundle, error));
        bundle.identifierTable = "0,851000000,6.25,-45\n";
        REQUIRE_FALSE(Provisioning::validate(bundle, error));
    }
    SECTION("bridge and patch omit identifier asset")
    {
        for (PeerType type : { PeerType::BRIDGE, PeerType::PATCH }) {
            bundle.type = type;
            REQUIRE_FALSE(Provisioning::validate(bundle, error));
            bundle.identifierTable.clear();
            REQUIRE(Provisioning::validate(bundle, error));
            bundle.identifierTable = hostBundle().identifierTable;
        }
    }
    SECTION("composition preserves local endpoint and forces updates")
    {
        yaml::Node bootstrap;
        REQUIRE(yaml::Parse(bootstrap, std::string("network:\n    address: localhost\n    port: 62031\n    id: 1234\n    password: secret\n    remoteProvision: true\n    updateLookups: false\n")));
        yaml::Node effective;
        REQUIRE(Provisioning::compose(bundle, bootstrap, "/private/iden.dat", effective, error));
        REQUIRE(effective["network"]["password"].as<std::string>() == "secret");
        REQUIRE(effective["network"]["updateLookups"].as<bool>());
        REQUIRE(effective["system"]["iden_table"]["file"].as<std::string>() == "/private/iden.dat");
        bootstrap["network"]["id"] = "1235";
        REQUIRE_FALSE(Provisioning::compose(bundle, bootstrap, "/private/iden.dat", effective, error));
    }
}

TEST_CASE("FNE loads externally staged per-peer configurations", "[fne][network][provisioning]")
{
    Repository repository;
    ProvisioningStore store(repository.path, true);
    std::string error;
    Bundle loaded;
    REQUIRE_FALSE(store.load(1234U, loaded, error));
    REQUIRE(error.empty());
    auto first = hostBundle();
    repository.stage(first);
    // Staged but not activated configurations are not served.
    REQUIRE_FALSE(store.load(1234U, loaded, error));
    repository.activate(first.peerId, first.revision);
    REQUIRE(store.load(1234U, loaded, error));
    REQUIRE(loaded.revision == 1U);
    auto second = hostBundle(1235U);
    second.identifierTable = "1,450000000,6.25,5,12.5\n";
    repository.stage(second);
    repository.activate(second.peerId, second.revision);
    first.revision = 2U;
    first.identifierTable = "2,460000000,6.25,5,12.5\n";
    repository.stage(first);
    REQUIRE(store.load(1234U, loaded, error));
    REQUIRE(loaded.revision == 1U);
    repository.activate(first.peerId, first.revision);
    REQUIRE(store.load(1235U, loaded, error));
    REQUIRE(loaded.identifierTable == second.identifierTable);
    REQUIRE(store.load(1234U, loaded, error));
    REQUIRE(loaded.revision == 2U);
    REQUIRE(loaded.identifierTable == first.identifierTable);
    SECTION("invalid YAML fails closed")
    {
        std::ofstream corrupt(repository.path + "/1234/2/config.yml", std::ios::trunc);
        corrupt << "invalid";
        corrupt.close();
        REQUIRE_FALSE(store.load(1234U, loaded, error));
        REQUIRE_FALSE(error.empty());
        REQUIRE(loaded.revision == 2U);
    }
    SECTION("missing identifier asset fails closed")
    {
        std::remove((repository.path + "/1234/2/iden_table.dat").c_str());
        REQUIRE_FALSE(store.load(1234U, loaded, error));
        REQUIRE_FALSE(error.empty());
    }
    SECTION("manifest identity mismatch fails closed")
    {
        std::ofstream manifest(repository.path + "/1234/2/manifest.yml", std::ios::trunc);
        manifest << "version: 1\npeerId: 1235\nrevision: 2\npeerType: host\n";
        manifest.close();
        REQUIRE_FALSE(store.load(1234U, loaded, error));
    }
    SECTION("management can select an earlier retained revision")
    {
        repository.activate(first.peerId, 1U);
        REQUIRE(store.load(1234U, loaded, error));
        REQUIRE(loaded.revision == 1U);
    }
    ProvisioningStore disabled(repository.path, false);
    REQUIRE_FALSE(disabled.enabled());
    REQUIRE(store.enabled());
    REQUIRE_FALSE(disabled.load(1234U, loaded, error));
}

TEST_CASE("Provisioning bootstrap receives an authenticated fragmented response", "[network][provisioning][socket]")
{
    // A real loopback UDP server exercises the shared client independently of normal registration.
    udp::Socket server(0U);
    REQUIRE(server.open(AF_INET));
    // Socket exposes no bound-port accessor. Use a resolved, explicitly bound loopback endpoint.
    server.close();
    const uint16_t port = 49000U + static_cast<uint16_t>(std::chrono::steady_clock::now().time_since_epoch().count() % 1000U);
    udp::Socket endpoint("127.0.0.1", port);
    REQUIRE(endpoint.open(AF_INET));
    FrameQueue queue(&endpoint, 9999U, false);
    bool served = false;
    std::thread responder([&]() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2U);
        while (std::chrono::steady_clock::now() < deadline) {
            int length = 0;
            sockaddr_storage sender {};
            uint32_t senderLength = 0U;
            frame::RTPHeader rtp;
            frame::RTPFNEHeader fne;
            auto bytes = queue.read(length, sender, senderLength, &rtp, &fne);
            if (bytes == nullptr) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2U));
                continue;
            }
            Request request;
            if (!Provisioning::decodeRequest(bytes.get(), length, "secret", static_cast<uint32_t>(std::time(nullptr)), request))
                continue;
            auto bundle = hostBundle();
            // Exercise multiple response fragments, without relying on compression ratio.
            for (uint32_t i = 0U; i < 200U; ++i)
                bundle.configuration += "# unique comment " + std::to_string(i * 7919U) + "\n";
            std::vector<uint8_t> wire;
            PacketBuffer packets(true, "Provisioning test");
            if (!Provisioning::encodeBundle(bundle, request.nonce, "secret", wire) || !packets.encode(wire.data(), wire.size()))
                return;
            for (auto& fragment : packets.fragments) {
                if (!queue.write(fragment.second->data, FRAG_SIZE, fne.getStreamId(), request.peerId, 9999U,
                        { NET_FUNC::PROVISION, NET_SUBFUNC::NOP }, 0U, sender, senderLength))
                    return;
            }
            served = true;
            return;
        }
    });
    BootstrapOptions options;
    options.address = "127.0.0.1";
    options.metadataPort = port;
    options.peerId = 1234U;
    options.password = "secret";
    options.timeoutMs = 2000U;
    options.attempts = 1U;
    Bundle response;
    std::string error;
    const bool success = Provisioning::fetch(options, response, error);
    responder.join();
    INFO(error);
    REQUIRE(served);
    REQUIRE(success);
    REQUIRE(response.peerId == 1234U);
    REQUIRE(response.identifierTable == hostBundle().identifierTable);
}

TEST_CASE("FNE provisions listed peers before registration", "[fne][network][provisioning][socket]")
{
    Repository repository;
    ProvisioningStore store(repository.path, true);
    auto published = hostBundle();
    std::string error;
    repository.stage(published);
    repository.activate(published.peerId, published.revision);
    const std::string filename = "unused-provisioning-test.yml";
    HostFNE host(filename);
    const bool aclEnabled = GENERATE(true, false);
    lookups::PeerListLookup peers("", 0U, aclEnabled, false);
    peers.addEntry(1234U, lookups::PeerId(1234U, "managed", "secret", false));
    peers.addEntry(1235U, lookups::PeerId(1235U, "unassigned", "secret", false));
    TrafficNetwork traffic(&host, "127.0.0.1", 62031U, 999999U, "fallback", "test-fne",
        false, false, false, false, true, true, true, true, true,
        0U, false, true, true, true, 5U, 10U, 2U);
    const uint16_t port = 50000U + static_cast<uint16_t>(std::chrono::steady_clock::now().time_since_epoch().count() % 1000U);
    MetadataNetwork metadata(&host, &traffic, "127.0.0.1", port, 2U);
    FNETestHooks::configureProvisioning(metadata, traffic, peers, repository.path, port);
    const bool opened = metadata.open();
    if (!opened)
        metadata.close();
    REQUIRE(opened);
    std::atomic<bool> stop { false };
    std::thread receiver([&]() {
        while (!stop.load()) {
            metadata.processNetwork();
            std::this_thread::sleep_for(std::chrono::milliseconds(1U));
        }
    });
    BootstrapOptions options;
    options.address = "127.0.0.1";
    options.metadataPort = port;
    options.peerId = 1234U;
    options.password = aclEnabled ? "secret" : "fallback";
    options.timeoutMs = 200U;
    options.attempts = 1U;
    Status expected = Status::BUNDLE;
    bool expectedSuccess = true;
    bool networkClient = false;
    SECTION("Network client before registration")
    {
        networkClient = true;
    }
    SECTION("full bundle")
    {
    }
    SECTION("unchanged revision")
    {
        options.revision = published.revision;
        expected = Status::UNCHANGED;
    }
    SECTION("wrong executable")
    {
        options.type = PeerType::PATCH;
        expected = Status::INCOMPATIBLE;
    }
    SECTION("unassigned peer")
    {
        options.peerId = 1235U;
        expected = Status::UNASSIGNED;
    }
    SECTION("unknown peer")
    {
        options.peerId = 1236U;
        expectedSuccess = false;
    }
    SECTION("wrong credentials")
    {
        options.password = "wrong";
        expectedSuccess = false;
    }
    Bundle response;
    bool success = false;
    if (networkClient) {
        Network client(options.address, static_cast<uint16_t>(port - 1U), 0U, options.peerId, options.password,
            true, false, false, false, false, false, true, true, false, false, false, false);
        bool completed = false;
        client.enable(true);
        client.setProvisioningResponseCallback([&](const Bundle& received, const std::string& failure) {
            response = received;
            error = failure;
            completed = true;
        });
        if (client.open() && client.writeProvisioningRequest(options.type, options.revision, 1000U)) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2U);
            while (!completed && std::chrono::steady_clock::now() < deadline) {
                client.clock(1U);
                std::this_thread::sleep_for(std::chrono::milliseconds(1U));
            }
        }
        success = completed && error.empty();
        client.close();
    } else {
        success = Provisioning::fetch(options, response, error);
    }
    stop.store(true);
    receiver.join();
    metadata.close();
    INFO(error);
    REQUIRE(success == expectedSuccess);
    if (success) {
        REQUIRE(response.status == expected);
        REQUIRE(response.peerId == options.peerId);
        if (expected == Status::BUNDLE)
            REQUIRE(response.identifierTable == published.identifierTable);
        else
            REQUIRE(response.configuration.empty());
    }
}

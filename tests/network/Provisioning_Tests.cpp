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
#include "common/lookups/IdenTableLookup.h"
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
                std::remove((peerPath + "/config.yml").c_str());
                std::remove((peerPath + "/iden_table.dat").c_str());

                removeDirectory(peerPath);
            }

            removeDirectory(path);
        }

        /* Writes current peer files as the external management tool would. */

        void stage(const Bundle& bundle)
        {
            const std::string peerPath = path + "/" + std::to_string(bundle.peerId);
            directory(peerPath);
            write(peerPath + "/config.yml", bundle.configuration);
            if (bundle.type == PeerType::HOST)
                write(peerPath + "/iden_table.dat", bundle.identifierTable);
            else
                std::remove((peerPath + "/iden_table.dat").c_str());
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
    const std::string expected = "5052513101010000000004d2000102030405060708090a0b0c0d0e0f6553f10044cdbed5f4d208d7d7361b2487f70a850890d15bf93d19d70adf91b926840da4";
    const char* digits = "0123456789abcdef";
    std::string hex;
    for (uint8_t byte : wire) {
        hex += digits[byte >> 4U];
        hex += digits[byte & 0x0FU];
    }
    REQUIRE(hex == expected);
    unsigned int length = 0U;
    uint8_t independent[32U];
    REQUIRE(HMAC(EVP_sha256(), "test-password", 13, wire.data(), 32U, independent, &length) != nullptr);
    REQUIRE(std::equal(wire.begin() + 32U, wire.end(), independent));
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
    SECTION("bootstrap-owned settings are accepted")
    {
        bundle.configuration += "    password: remote-password\n";
        REQUIRE(Provisioning::validate(bundle, error));
    }
    SECTION("central lookups cannot be disabled")
    {
        bundle.configuration = "system:\n    identity: managed\nnetwork:\n    remoteProvision: true\n    updateLookups: false\n";
        REQUIRE_FALSE(Provisioning::validate(bundle, error));
    }
    SECTION("host requires table")
    {
        bundle.identifierTable.clear();
        REQUIRE_FALSE(Provisioning::validate(bundle, error));
    }
    SECTION("standard trailing commas and line endings are accepted")
    {
        for (const std::string ending : { "\n", "\r\n", " \t\r\n" }) {
            bundle.identifierTable = "# standard bandplan" + ending +
                "0,851006250,6.25,-45.000,12.5," + ending +
                "15,935001250,6.25,-39.00000,12.5," + ending;
            REQUIRE(Provisioning::validate(bundle, error));
            lookups::IdenTableLookup table("", 0U, bundle.identifierTable);
            REQUIRE(table.read());
            REQUIRE(table.find(0U).baseFrequency() == 851006250U);
            REQUIRE(table.find(15U).baseFrequency() == 935001250U);
        }
    }
    SECTION("extra or empty columns are rejected")
    {
        for (const std::string row : { "0,851006250,6.25,-45,12.5,,\n", "0,851006250,6.25,-45,12.5,1\n", "0,851006250,,6.25,12.5,\n" }) {
            bundle.identifierTable = row;
            REQUIRE_FALSE(Provisioning::validate(bundle, error));
        }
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
    SECTION("bridge and patch do not require a lookup configuration option")
    {
        for (PeerType type : { PeerType::BRIDGE, PeerType::PATCH }) {
            bundle.type = type;
            bundle.identifierTable.clear();
            bundle.configuration = "system:\n    identity: managed\nnetwork:\n    remoteProvision: true\n";
            REQUIRE(Provisioning::validate(bundle, error));
            bundle.configuration += "    updateLookups: false\n";
            REQUIRE(Provisioning::validate(bundle, error));
        }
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
        bundle.configuration = "system:\n    identity: managed\n    iden_table:\n        file: /remote/iden_table.dat\nnetwork:\n    remoteProvision: true\n    updateLookups: true\n";
        REQUIRE(Provisioning::validate(bundle, error));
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
    REQUIRE_FALSE(store.load(1234U, PeerType::HOST, loaded, error));
    REQUIRE(error.empty());
    auto first = hostBundle();
    repository.stage(first);
    REQUIRE(store.load(1234U, PeerType::HOST, loaded, error));
    auto second = hostBundle(1235U);
    second.identifierTable = "1,450000000,6.25,5,12.5\n";
    repository.stage(second);
    first.identifierTable = "2,460000000,6.25,5,12.5\n";
    repository.stage(first);
    REQUIRE(store.load(1234U, PeerType::HOST, loaded, error));
    REQUIRE(loaded.identifierTable == first.identifierTable);
    REQUIRE(store.load(1235U, PeerType::HOST, loaded, error));
    REQUIRE(loaded.identifierTable == second.identifierTable);
    REQUIRE(store.load(1234U, PeerType::HOST, loaded, error));
    REQUIRE(loaded.identifierTable == first.identifierTable);
    SECTION("invalid YAML fails closed")
    {
        std::ofstream corrupt(repository.path + "/1234/config.yml", std::ios::trunc);
        corrupt << "invalid";
        corrupt.close();
        REQUIRE_FALSE(store.load(1234U, PeerType::HOST, loaded, error));
        REQUIRE_FALSE(error.empty());
    }
    SECTION("missing identifier asset fails closed")
    {
        std::remove((repository.path + "/1234/iden_table.dat").c_str());
        REQUIRE_FALSE(store.load(1234U, PeerType::HOST, loaded, error));
        REQUIRE_FALSE(error.empty());
    }
    SECTION("wrong executable profile fails closed")
    {
        REQUIRE_FALSE(store.load(1234U, PeerType::PATCH, loaded, error));
        REQUIRE_FALSE(error.empty());
    }
    SECTION("file replacement is visible immediately")
    {
        first.configuration = "system:\n    identity: replaced\nnetwork:\n    remoteProvision: true\n    updateLookups: true\n";
        repository.stage(first);
        REQUIRE(store.load(1234U, PeerType::HOST, loaded, error));
        REQUIRE(loaded.configuration == first.configuration);
    }
    ProvisioningStore disabled(repository.path, false);
    REQUIRE_FALSE(disabled.enabled());
    REQUIRE(store.enabled());
    REQUIRE_FALSE(disabled.load(1234U, PeerType::HOST, loaded, error));
}

TEST_CASE("Provisioning bootstrap receives an authenticated fragmented response", "[network][provisioning][socket]")
{
    const auto type = GENERATE(PeerType::HOST, PeerType::BRIDGE, PeerType::PATCH);
    const auto status = GENERATE(Status::BUNDLE, Status::UNASSIGNED, Status::INCOMPATIBLE, Status::UNAVAILABLE);
    const uint32_t keyLength = GENERATE(0U, 32U, 64U);
    const std::string key = "000102030405060708090A0B0C0D0E0F";
    uint8_t transportKey[32U];
    for (size_t i = 0U; i < 16U; ++i) {
        transportKey[i] = i;
        transportKey[i + 16U] = i;
    }
    // A real loopback UDP server exercises the shared client independently of normal registration.
    udp::Socket server(0U);
    REQUIRE(server.open(AF_INET));
    // Socket exposes no bound-port accessor. Use a resolved, explicitly bound loopback endpoint.
    server.close();
    const uint16_t port = 49000U + static_cast<uint16_t>(std::chrono::steady_clock::now().time_since_epoch().count() % 1000U);
    udp::Socket endpoint("127.0.0.1", port);
    REQUIRE(endpoint.open(AF_INET));
    if (keyLength != 0U)
        endpoint.setPresharedKey(transportKey);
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
            bundle.type = type;
            bundle.status = status;
            bundle.configuration += "    enable: true\n";
            if (type != PeerType::HOST)
                bundle.identifierTable.clear();
            // Exercise multiple response fragments, without relying on compression ratio.
            for (uint32_t i = 0U; i < 200U; ++i)
                bundle.configuration += "# unique comment " + std::to_string(i * 7919U) + "\n";
            if (status != Status::BUNDLE) {
                bundle.configuration.clear();
                bundle.identifierTable.clear();
            }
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
    yaml::Node configuration;
    yaml::Parse(configuration, std::string("system:\n    identity: local\nnetwork:\n    remoteProvision: true\n    address: 127.0.0.1\n    port: ") +
        std::to_string(port - 1U) + "\n    id: 1234\n    password: secret\n");
    if (keyLength != 0U) {
        configuration["network"]["encrypted"] = "true";
        configuration["network"]["presharedKey"] = keyLength == 32U ? key : key + key;
    }
    std::string identifierTable;
    std::string error;
    const bool success = Provisioning::loadStartup(configuration, type, identifierTable, error);
    responder.join();
    INFO(error);
    REQUIRE(served);
    REQUIRE(success == (status == Status::BUNDLE));
    REQUIRE(configuration["network"]["password"].as<std::string>() == "secret");
    if (success) {
        REQUIRE(error.empty());
        REQUIRE(configuration["system"]["identity"].as<std::string>() == "managed");
        if (type == PeerType::HOST)
            REQUIRE(configuration["network"]["updateLookups"].as<bool>());
        else
            REQUIRE(configuration["network"]["updateLookups"].isNone());
        REQUIRE(identifierTable == (type == PeerType::HOST ? hostBundle().identifierTable : ""));
    } else {
        REQUIRE_FALSE(error.empty());
        REQUIRE(identifierTable.empty());
        REQUIRE(configuration["system"]["identity"].as<std::string>() == "local");
    }
}

TEST_CASE("FNE provisions listed peers before registration", "[fne][network][provisioning][socket]")
{
    Repository repository;
    ProvisioningStore store(repository.path, true);
    auto published = hostBundle();
    std::string error;
    published.configuration = "system:\n    identity: managed\n    iden_table:\n        file: /remote/iden_table.dat\nnetwork:\n    remoteProvision: true\n    updateLookups: true\n";
    repository.stage(published);
    const std::string filename = "unused-provisioning-test.yml";
    HostFNE host(filename);
    const bool aclEnabled = GENERATE(true, false);
    lookups::PeerListLookup peers("", 0U, aclEnabled, false);
    peers.addEntry(1234U, lookups::PeerId(1234U, "managed", "secret", false));
    peers.addEntry(1235U, lookups::PeerId(1235U, "unassigned", "secret", false));
    TrafficNetwork traffic(&host, "127.0.0.1", 62031U, 999999U, "fallback", "test-fne",
        false, false, false, false, true, true, true, true, true,
        0U, false, true, true, true, 5U, 10U, 2U);
    // Keep the metadata listener outside the default ephemeral range used by bootstrap clients.
    const uint16_t port = 20000U + static_cast<uint16_t>(std::chrono::steady_clock::now().time_since_epoch().count() % 1000U);
    MetadataNetwork metadata(&host, &traffic, "127.0.0.1", port, 2U);
    FNETestHooks::configureProvisioning(metadata, traffic, peers, repository.path, port);
    const bool opened = metadata.open();
    if (!opened)
        metadata.close();
    REQUIRE(opened);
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
    bool startupClient = false;
    yaml::Node startup;
    SECTION("Network client before registration")
    {
        networkClient = true;
    }
    SECTION("host startup")
    {
        startupClient = true;
    }
    SECTION("bridge startup")
    {
        startupClient = true;
        options.type = PeerType::BRIDGE;
    }
    SECTION("patch startup")
    {
        startupClient = true;
        options.type = PeerType::PATCH;
    }
    SECTION("full bundle")
    {
    }
    SECTION("provisioning disabled through traffic options")
    {
        yaml::Node conf;
        conf["provisioning"]["enable"] = "false";
        conf["provisioning"]["filePath"] = repository.path;
        traffic.setOptions(conf, false);
        expectedSuccess = false;
    }
    SECTION("provisioning defaults to disabled when omitted")
    {
        yaml::Node conf;
        traffic.setOptions(conf, false);
        expectedSuccess = false;
    }
    SECTION("configured provisioning directory is used")
    {
        yaml::Node conf;
        conf["provisioning"]["enable"] = "true";
        conf["provisioning"]["filePath"] = repository.path + "/missing";
        traffic.setOptions(conf, true);
        expected = Status::UNAVAILABLE;
    }
    SECTION("invalid stored configuration reports unavailable")
    {
        published.configuration = "invalid";
        repository.stage(published);
        expected = Status::UNAVAILABLE;
    }
    SECTION("wrong executable")
    {
        options.type = PeerType::PATCH;
        expected = Status::UNAVAILABLE;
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
    if (startupClient) {
        published.type = options.type;
        if (options.type != PeerType::HOST) {
            published.identifierTable.clear();
            const std::string lookupOption = "    updateLookups: true\n";
            published.configuration.erase(published.configuration.find(lookupOption), lookupOption.size());
        }
        published.configuration += "    enable: true\n";
        repository.stage(published);
        yaml::Parse(startup, std::string("system:\n    identity: local\nnetwork:\n    remoteProvision: true\n    address: 127.0.0.1\n    port: ") +
            std::to_string(port - 1U) + "\n    id: 1234\n    password: " + options.password + "\n");
    }
    std::atomic<bool> stop { false };
    std::thread receiver([&]() {
        while (!stop.load()) {
            metadata.processNetwork();
            std::this_thread::sleep_for(std::chrono::milliseconds(1U));
        }
    });
    Bundle response;
    std::string identifierTable;
    bool success = false;
    if (startupClient) {
        success = Provisioning::loadStartup(startup, options.type, identifierTable, error);
    } else if (networkClient) {
        Network client(options.address, static_cast<uint16_t>(port - 1U), 0U, options.peerId, options.password,
            true, false, false, false, false, false, true, true, false, false, false, false);
        bool completed = false;
        client.enable(true);
        client.setProvisioningResponseCallback([&](const Bundle& received, const std::string& failure) {
            response = received;
            error = failure;
            completed = true;
        });
        if (client.open() && client.writeProvisioningRequest(options.type, 1000U)) {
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
    if (startupClient) {
        REQUIRE(error.empty());
        REQUIRE(startup["system"]["identity"].as<std::string>() == "managed");
        REQUIRE(startup["network"]["id"].as<uint32_t>() == 1234U);
        REQUIRE(startup["network"]["password"].as<std::string>() == options.password);
        REQUIRE(startup["network"]["port"].as<uint32_t>() == port - 1U);
        REQUIRE(startup["network"]["remoteProvision"].as<bool>());
        if (options.type == PeerType::HOST)
            REQUIRE(startup["network"]["updateLookups"].as<bool>());
        else
            REQUIRE(startup["network"]["updateLookups"].isNone());
        REQUIRE(identifierTable == published.identifierTable);
        if (options.type == PeerType::HOST) {
            REQUIRE(startup["system"]["iden_table"]["file"].as<std::string>() == "FNE-provisioned");
            lookups::IdenTableLookup table("FNE-provisioned", 0U, identifierTable);
            REQUIRE(table.read());
            REQUIRE(table.find(0U).baseFrequency() == 851000000U);
        }
    } else if (success) {
        REQUIRE(response.status == expected);
        REQUIRE(response.peerId == options.peerId);
        if (expected == Status::BUNDLE)
            REQUIRE(response.identifierTable == published.identifierTable);
        else
            REQUIRE(response.configuration.empty());
    }
}

TEST_CASE("Startup provisioning leaves local configuration intact until a usable bundle arrives", "[network][provisioning]")
{
    yaml::Node configuration;
    yaml::Parse(configuration, std::string("system:\n    identity: local\nnetwork:\n    remoteProvision: false\n"));
    std::string identifierTable;
    std::string error;
    REQUIRE(Provisioning::loadStartup(configuration, PeerType::HOST, identifierTable, error));
    REQUIRE(configuration["system"]["identity"].as<std::string>() == "local");
    REQUIRE(identifierTable.empty());
    REQUIRE(error.empty());
    configuration["network"]["remoteProvision"] = "true";
    SECTION("traffic port cannot overflow metadata port")
    {
        configuration["network"]["port"] = "65535";
    }
    SECTION("negative port is rejected")
    {
        configuration["network"]["port"] = "-1";
    }
    SECTION("local port must fit the wire width")
    {
        configuration["network"]["local"] = "65536";
    }
    SECTION("encryption must have a complete valid key")
    {
        configuration["network"]["encrypted"] = "true";
        configuration["network"]["presharedKey"] = "invalid";
    }
    SECTION("credentials are required")
    {
        configuration["network"]["address"] = "127.0.0.1";
        configuration["network"]["id"] = "1234";
    }
    REQUIRE_FALSE(Provisioning::loadStartup(configuration, PeerType::HOST, identifierTable, error));
    REQUIRE_FALSE(error.empty());
    REQUIRE(configuration["system"]["identity"].as<std::string>() == "local");
}

TEST_CASE("Provisioned identifier tables remain independent without local files", "[network][provisioning][lookups]")
{
    lookups::IdenTableLookup first("", 0U, "0,851000000,0,-45,12.5\n");
    lookups::IdenTableLookup second("", 0U, "0,852000000,6.25,-45,12.5\n");
    REQUIRE(first.read());
    REQUIRE(second.read());
    REQUIRE(first.find(0U).baseFrequency() == 851000000U);
    REQUIRE(second.find(0U).baseFrequency() == 852000000U);
    REQUIRE(first.find(0U).chSpaceKhz() == 6.25F);
    REQUIRE(first.reload());
    REQUIRE(first.find(0U).baseFrequency() == 851000000U);
}

TEST_CASE("Provisioning status response has independent known wire bytes", "[network][provisioning]")
{
    Bundle bundle;
    bundle.peerId = 1234U;
    bundle.status = Status::UNASSIGNED;
    std::array<uint8_t, 16U> nonce {};
    for (size_t i = 0U; i < nonce.size(); ++i)
        nonce[i] = i;
    UInt8Array wire;
    size_t length = 0U;
    REQUIRE(Provisioning::encodeBundle(bundle, nonce, "test-password", wire, length));
    // Calculated independently with Python struct.pack and hmac.new(..., hashlib.sha256).
    const std::string expected = "5052423101010100000004d2000102030405060708090a0b0c0d0e0f00000000000000004c58ec7ad584c41edd6806ba080f9638de98f0045f9c7ebe290884c09709e71f";
    const char* digits = "0123456789abcdef";
    std::string hex;
    for (size_t i = 0U; i < length; ++i) {
        hex += digits[wire[i] >> 4U];
        hex += digits[wire[i] & 0x0FU];
    }
    REQUIRE(hex == expected);
    Bundle decoded;
    REQUIRE(Provisioning::decodeBundle(wire.get(), length, nonce, "test-password", decoded));
    REQUIRE(decoded.status == Status::UNASSIGNED);
    REQUIRE(decoded.peerId == bundle.peerId);
    for (size_t i = 0U; i < length; ++i)
        REQUIRE_FALSE(Provisioning::decodeBundle(wire.get(), i, nonce, "test-password", decoded));
}

TEST_CASE("Managed connection settings never override local bootstrap ownership", "[network][provisioning]")
{
    const auto type = GENERATE(PeerType::HOST, PeerType::BRIDGE, PeerType::PATCH);
    auto bundle = hostBundle();
    bundle.type = type;
    if (type != PeerType::HOST)
        bundle.identifierTable.clear();
    bundle.configuration += "    address: remote.invalid\n    port: 1000\n    local: 1001\n    id: 9999\n    password: remote-password\n    encrypted: true\n    presharedKey: remote-key\n    jitter: 700\n";
    std::string error;
    REQUIRE(Provisioning::validate(bundle, error));
    yaml::Node bootstrap;
    REQUIRE(yaml::Parse(bootstrap, std::string("network:\n    address: localhost\n    id: 1234\n    password: local-password\n    remoteProvision: true\n")));
    bool optionalFields = false;
    SECTION("omitted optional fields use application defaults")
    {
    }
    SECTION("explicit optional fields remain locally owned")
    {
        optionalFields = true;
        bootstrap["network"]["port"] = "62032";
        bootstrap["network"]["local"] = "4568";
        bootstrap["network"]["encrypted"] = "false";
        bootstrap["network"]["presharedKey"] = "local-key";
    }
    yaml::Node effective;
    REQUIRE(Provisioning::compose(bundle, bootstrap, "/private/iden.dat", effective, error));
    REQUIRE(effective["network"]["address"].as<std::string>() == "localhost");
    REQUIRE(effective["network"]["id"].as<uint32_t>() == 1234U);
    REQUIRE(effective["network"]["password"].as<std::string>() == "local-password");
    REQUIRE(effective["network"]["remoteProvision"].as<bool>());
    if (type == PeerType::HOST)
        REQUIRE(effective["network"]["updateLookups"].as<bool>());
    else
        REQUIRE(effective["network"]["updateLookups"].isNone());
    REQUIRE(effective["network"]["jitter"].as<uint32_t>() == 700U);
    if (optionalFields) {
        REQUIRE(effective["network"]["port"].as<uint32_t>() == 62032U);
        REQUIRE(effective["network"]["local"].as<uint32_t>() == 4568U);
        REQUIRE_FALSE(effective["network"]["encrypted"].as<bool>());
        REQUIRE(effective["network"]["presharedKey"].as<std::string>() == "local-key");
    } else {
        for (const char* key : { "port", "local", "encrypted", "presharedKey" }) {
            REQUIRE(effective["network"][key].isNone());
            REQUIRE(bootstrap["network"][key].isNone());
        }
    }
}

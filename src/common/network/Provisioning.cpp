// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Digital Voice Modem - Common Library
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Bryan Biedenkapp, N2PLL
 * 
 */
#include "common/Defines.h"
#include "common/BitManipulation.h"
#include "common/network/Provisioning.h"
#include "common/network/FrameQueue.h"
#include "common/network/PacketBuffer.h"
#include "common/edac/SHA256.h"

#include <openssl/rand.h>
#include <algorithm>
#include <chrono>
#include <set>
#include <sstream>
#include <thread>

using namespace network;
using namespace network::provisioning;

// ---------------------------------------------------------------------------
//  Constants
// ---------------------------------------------------------------------------

const char* const LOCAL_NETWORK_FIELDS[] = {
    "address", "port", "local", "id", "password", "encrypted", "presharedKey"
};

// ---------------------------------------------------------------------------
//  Public Class Members
// ---------------------------------------------------------------------------

/* Encodes the fixed request and its authentication tag. */

bool Provisioning::encodeRequest(const Request& request, const std::string& password, std::vector<uint8_t>& data)
{
    data.resize(REQUEST_SIZE);

    // encode the request into the provided data buffer
    if (!encodeRequest(request, password, data.data(), data.size())) {
        data.clear();
        return false;
    }

    return true;
}

/* Encodes directly into a caller-owned fixed request buffer. */

bool Provisioning::encodeRequest(const Request& request, const std::string& password, uint8_t* data, size_t length)
{
    if (data == nullptr || length < REQUEST_SIZE || request.peerId == 0U || request.peerId > 999999999U ||
        !validType(request.type) || password.empty())
        return false;
        
    ::memset(data, 0, REQUEST_SIZE);
    ::memcpy(data, "PRQ1", 4U);
    data[4U] = VERSION;
    data[5U] = static_cast<uint8_t>(request.type);

    SET_UINT32(request.peerId, data, 8U);

    std::copy(request.nonce.begin(), request.nonce.end(), data + 12U);

    SET_UINT32(request.timestamp, data, 28U);

    // compute the authentication code for the request fields
    const auto mac = authenticate(data, 32U, password);
    std::copy(mac.begin(), mac.end(), data + 32U);

    return true;
}

/* Authenticates before committing request fields. */

bool Provisioning::decodeRequest(const uint8_t* data, size_t length, const std::string& password, uint32_t now, Request& request)
{
    if (data == nullptr || length != REQUEST_SIZE || password.empty() || std::memcmp(data, "PRQ1", 4U) != 0 ||
        data[4U] != VERSION || data[6U] != 0U || data[7U] != 0U || !authentic(data, length, password))
        return false;

    Request candidate;
    candidate.type = static_cast<PeerType>(data[5U]);
    candidate.peerId = GET_UINT32(data, 8U);

    std::copy(data + 12U, data + 28U, candidate.nonce.begin());

    candidate.timestamp = GET_UINT32(data, 28U);

    // calculate the time skew between the current time and the candidate's timestamp
    const uint32_t skew = now > candidate.timestamp ? now - candidate.timestamp : candidate.timestamp - now;
    if (!validType(candidate.type) || candidate.peerId == 0U || candidate.peerId > 999999999U || skew > 60U)
        return false;

    request = candidate;

    return true;
}

/* Encodes a configuration bundle or an asset-free status response. */

bool Provisioning::encodeBundle(const Bundle& bundle, const std::array<uint8_t, 16U>& nonce, const std::string& password, std::vector<uint8_t>& data)
{
    data.clear();
    UInt8Array buffer;
    size_t length = 0U;
    if (!encodeBundle(bundle, nonce, password, buffer, length))
        return false;
    data.assign(buffer.get(), buffer.get() + length);
    return true;
}

/* Encodes directly into an owned byte array after validating bundle bounds. */

bool Provisioning::encodeBundle(const Bundle& bundle, const std::array<uint8_t, 16U>& nonce, const std::string& password, UInt8Array& data, size_t& length)
{
    data.reset();
    length = 0U;
    if (password.empty() || !validBundle(bundle))
        return false;

    length = BUNDLE_HEADER_SIZE + bundle.configuration.size() + bundle.identifierTable.size() + 32U;
    data = std::make_unique<uint8_t[]>(length);

    ::memcpy(data.get(), "PRB1", 4U);
    data[4U] = VERSION;
    data[5U] = static_cast<uint8_t>(bundle.type);
    data[6U] = static_cast<uint8_t>(bundle.status);

    SET_UINT32(bundle.peerId, data.get(), 8U);

    std::copy(nonce.begin(), nonce.end(), data.get() + 12U);

    SET_UINT32(static_cast<uint32_t>(bundle.configuration.size()), data.get(), 28U);
    SET_UINT32(static_cast<uint32_t>(bundle.identifierTable.size()), data.get(), 32U);

    auto out = std::copy(bundle.configuration.begin(), bundle.configuration.end(), data.get() + BUNDLE_HEADER_SIZE);
    std::copy(bundle.identifierTable.begin(), bundle.identifierTable.end(), out);

    // compute and append the authentication code for the bundle data
    const auto mac = authenticate(data.get(), length - 32U, password);
    std::copy(mac.begin(), mac.end(), (data.get() + length) - 32U);

    return true;
}

/* Verifies the complete response before exposing its assets. */

bool Provisioning::decodeBundle(const uint8_t* data, size_t length, const std::array<uint8_t, 16U>& nonce, const std::string& password, Bundle& bundle)
{
    if (data == nullptr || password.empty() || length < BUNDLE_HEADER_SIZE + 32U || length > MAX_BUNDLE_SIZE ||
        std::memcmp(data, "PRB1", 4U) != 0 || data[4U] != VERSION || data[7U] != 0U ||
        !std::equal(nonce.begin(), nonce.end(), data + 12U) || !authentic(data, length, password))
        return false;

    const uint32_t yamlLength = GET_UINT32(data, 28U);
    const uint32_t idenLength = GET_UINT32(data, 32U);
    const size_t assets = length - BUNDLE_HEADER_SIZE - 32U;
    if (yamlLength > assets || idenLength != assets - yamlLength)
        return false;

    // extract and validate the candidate bundle from the provided data
    Bundle candidate;
    candidate.peerId = GET_UINT32(data, 8U);
    candidate.type = static_cast<PeerType>(data[5U]);
    candidate.status = static_cast<Status>(data[6U]);
    candidate.configuration.assign(reinterpret_cast<const char*>(data + BUNDLE_HEADER_SIZE), yamlLength);
    candidate.identifierTable.assign(reinterpret_cast<const char*>(data + BUNDLE_HEADER_SIZE + yamlLength), idenLength);

    // validate the extracted candidate bundle before accepting it
    if (!validBundle(candidate))
        return false;

    bundle = std::move(candidate);

    return true;
}

/* Checks managed asset ownership without opening hardware or operational sockets. */

bool Provisioning::validate(const Bundle& bundle, std::string& error)
{
    error.clear();

    if (bundle.status != Status::BUNDLE || !validBundle(bundle)) {
        error = "invalid bundle envelope";
        return false;
    }
    try {
        yaml::Node conf;
        if (bundle.configuration.find('\0') != std::string::npos || !yaml::Parse(conf, bundle.configuration) || !conf.isMap() ||
            !conf["network"].isMap() || !conf["system"].isMap()) {
            error = "configuration requires system and network mappings";
            return false;
        }

        // extract the network mapping from the configuration
        yaml::Node network = conf["network"];
        if (network["remoteProvision"].as<std::string>("") != "true") {
            error = "managed configuration requires remoteProvision true";
            return false;
        }

        if (bundle.type == PeerType::HOST && network["updateLookups"].as<std::string>("") != "true") {
            error = "managed host configuration requires updateLookups true";
            return false;
        }

        // check that the bundle type is consistent with the expected peer type for hosts
        if (bundle.type != PeerType::HOST) {
            if (!bundle.identifierTable.empty()) {
                error = "identifier tables are only supported for hosts";
                return false;
            }
            return true;
        }
    }
    catch (const std::exception&) {
        error = "invalid managed YAML";
        return false;
    }

    // parse and validate the identifier table entries
    std::istringstream table(bundle.identifierTable);
    std::set<uint32_t> ids;
    std::string line;

    while (std::getline(table, line)) {
        const size_t first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos || line[first] == '#')
            continue;

        // The standard table format permits a trailing comma; trim line endings before tokenizing.
        const size_t last = line.find_last_not_of(" \t\r");
        std::istringstream row(line.substr(0U, last + 1U));
        std::string field;
        std::vector<double> fields;
        while (std::getline(row, field, ',')) {
            double value = 0.0;

            if (!number(field, value)) {
                error = "invalid identifier-table numeric field";
                return false;
            }

            fields.push_back(value);
        }

        // validate the identifier table entry format and value ranges
        if (fields.size() != 5U || fields[0U] < 0.0 || fields[0U] > 255.0 ||
            std::floor(fields[0U]) != fields[0U] || fields[1U] <= 0.0 || fields[1U] > std::numeric_limits<uint32_t>::max() ||
            std::floor(fields[1U]) != fields[1U] || fields[2U] < 0.0 || fields[2U] > 125000.0 || fields[4U] <= 0.0 ||
            !ids.insert(static_cast<uint32_t>(fields[0U])).second) {
            error = "invalid or duplicate identifier-table entry";
            return false;
        }
    }

    if (ids.empty()) {
        error = "host publication requires an identifier table";
        return false;
    }

    return true;
}

/* Overlays only explicitly locally owned connection fields. */

bool Provisioning::compose(const Bundle& bundle, const yaml::Node& bootstrap, const std::string& identifierPath, yaml::Node& effective, std::string& error)
{
    if (!validate(bundle, error))
        return false;

    try {
        yaml::Node localRoot = bootstrap;
        yaml::Node local = localRoot["network"];
        if (!local.isMap() || local["id"].as<uint32_t>(0U) != bundle.peerId ||
            local["remoteProvision"].as<std::string>("") != "true" ||
            local["address"].as<std::string>("").empty() || local["password"].as<std::string>("").empty() ||
            (bundle.type == PeerType::HOST && identifierPath.empty())) {
            error = "invalid bootstrap identity or connection settings";
            return false;
        }

        yaml::Node candidate;
        yaml::Parse(candidate, bundle.configuration);
        for (const char* key : LOCAL_NETWORK_FIELDS) {
            // discard managed connection settings even when the bootstrap omits an optional field
            candidate["network"].erase(key);
            if (!local[key].isNone())
                candidate["network"][key] = local[key];
        }

        candidate["network"]["remoteProvision"] = "true";
        if (bundle.type == PeerType::HOST)
            candidate["network"]["updateLookups"] = "true";
        else
            candidate["network"].erase("updateLookups");

        if (bundle.type == PeerType::HOST)
            candidate["system"]["iden_table"]["file"] = identifierPath;

        effective = candidate;

        return true;
    }
    catch (const std::exception&) {
        error = "cannot compose effective configuration";
        return false;
    }
}

/* Fetches before normal peer registration using a temporary metadata socket. */

bool Provisioning::fetch(const BootstrapOptions& options, Bundle& bundle, std::string& error)
{
    error.clear();

    if (options.address.empty() || options.metadataPort == 0U || options.peerId == 0U || options.peerId >= 999999999U ||
        !validType(options.type) || options.password.empty() || options.attempts == 0U || options.attempts > 5U ||
        options.timeoutMs == 0U || options.timeoutMs > 120000U || (!options.presharedKey.empty() && options.presharedKey.size() != 32U)) {
        error = "invalid bootstrap options";
        return false;
    }

    sockaddr_storage remote {};
    uint32_t remoteLength = 0U;
    udp::Socket socket(options.localPort);
    if (udp::Socket::lookup(options.address, options.metadataPort, remote, remoteLength) != 0 || !socket.open(remote)) {
        error = "cannot open provisioning endpoint";
        return false;
    }

    if (!options.presharedKey.empty())
        socket.setPresharedKey(options.presharedKey.data());

    // create a frame queue for sending and receiving provisioning frames
    FrameQueue queue(&socket, options.peerId, false);
    for (uint8_t attempt = 0U; attempt < options.attempts; ++attempt) {
        Request request;
        request.peerId = options.peerId;
        request.type = options.type;
        request.timestamp = static_cast<uint32_t>(std::time(nullptr));
        uint32_t streamId = 0U;

        // generate a random nonce and stream ID for the provisioning request
        if (RAND_bytes(request.nonce.data(), request.nonce.size()) != 1 ||
            RAND_bytes(reinterpret_cast<uint8_t*>(&streamId), sizeof(streamId)) != 1 || streamId == 0U) {
            error = "cannot generate provisioning challenge";
            return false;
        }

        // encode the provisioning request and send it to the remote metadata endpoint
        uint8_t data[REQUEST_SIZE] = {};
        if (!encodeRequest(request, options.password, data, sizeof(data)) || 
            !queue.write(data, sizeof(data), streamId, options.peerId, options.peerId, { NET_FUNC::PROVISION, NET_SUBFUNC::NOP }, RTP_END_OF_CALL_SEQ, remote, remoteLength)) {
            error = "cannot send provisioning request";
            return false;
        }

        // wait for the provisioning response until the timeout is reached
        PacketBuffer packets(true, "Provisioning");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(options.timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            sockaddr_storage sender {};
            uint32_t senderLength = 0U;
            int length = 0;
            frame::RTPHeader rtp;
            frame::RTPFNEHeader fne;

            // read the next packet from the frame queue
            auto payload = queue.read(length, sender, senderLength, &rtp, &fne);
            if (payload == nullptr) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2U));
                continue;
            }

            // ignore packets that do not match the expected remote address, function, subfunction, stream ID, peer ID, or fragment size
            if (!udp::Socket::match(remote, sender) || fne.getFunction() != NET_FUNC::PROVISION ||
                fne.getSubFunction() != NET_SUBFUNC::NOP || fne.getStreamId() != streamId ||
                fne.getPeerId() != options.peerId || length != FRAG_SIZE)
                continue;

            // decode the received fragment and check if the complete bundle has been assembled
            uint8_t* assembled = nullptr;
            uint32_t assembledLength = 0U;
            const bool complete = packets.decode(payload.get(), &assembled, &assembledLength);
            UInt8Array owner(assembled);
            if (!complete)
                continue;

            // decode and validate the provisioning bundle using the provided nonce and password
            Bundle response;
            if (!decodeBundle(owner.get(), assembledLength, request.nonce, options.password, response) ||
                response.peerId != options.peerId || response.type != options.type) {
                error = "invalid provisioning response";
                return false;
            }

            // if the response indicates a new bundle, validate it using the provided error string
            if (response.status == Status::BUNDLE && !validate(response, error))
                return false;

            bundle = std::move(response);

            return true;
        }
    }

    error = "provisioning request timed out";
    return false;
}

/* Completes bootstrap before any operational configuration is consumed. */

bool Provisioning::loadStartup(yaml::Node& configuration, PeerType type, std::string& identifierTable, std::string& error)
{
    identifierTable.clear();
    error.clear();
    try {
        yaml::Node bootstrap = configuration;
        yaml::Node local = bootstrap["network"];
        if (!local["remoteProvision"].as<bool>(false))
            return true;

        const uint32_t port = local["port"].as<uint32_t>(TRAFFIC_DEFAULT_PORT);
        const uint32_t localPort = local["local"].as<uint32_t>(0U);
        if (port == 0U || port >= 65535U || localPort > 65535U) {
            error = "invalid bootstrap network port";
            return false;
        }

        // prepare bootstrap options for the remote provisioning request
        BootstrapOptions options;
        options.address = local["address"].as<std::string>();
        options.metadataPort = static_cast<uint16_t>(port + 1U);
        options.peerId = local["id"].as<uint32_t>(0U);
        options.password = local["password"].as<std::string>();
        options.type = type;

        if (local["encrypted"].as<bool>(false)) {
            std::string key = local["presharedKey"].as<std::string>();
            if (key.size() == 32U)
                key += key;
            if (key.size() != 64U || key.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
                error = "invalid bootstrap transport encryption key";
                return false;
            }
            options.presharedKey.resize(32U);
            for (size_t i = 0U; i < options.presharedKey.size(); ++i)
                options.presharedKey[i] = static_cast<uint8_t>(std::strtoul(key.substr(i * 2U, 2U).c_str(), nullptr, 16));
        }

        // fetch the provisioning bundle from the remote server using the prepared options
        Bundle bundle;
        if (!fetch(options, bundle, error))
            return false;
        if (bundle.status != Status::BUNDLE) {
            switch (bundle.status) {
            case Status::UNASSIGNED:
                error = "no provisioning assignment for this peer";
                break;
            case Status::INCOMPATIBLE:
                error = "provisioning assignment has the wrong executable type";
                break;
            case Status::UNAVAILABLE:
                error = "provisioning assignment is unavailable";
                break;
            default:
                error = "provisioning requires a complete startup bundle";
                break;
            }
            return false;
        }

        yaml::Node effective;
        // the host consumes the supplied table in memory; this marker is never opened as a file
        if (!compose(bundle, configuration, "FNE-provisioned", effective, error))
            return false;

        if (type == PeerType::HOST && !effective["network"]["enable"].as<bool>(false)) {
            error = "provisioned host must enable networking for central lookups";
            return false;
        }

        identifierTable = std::move(bundle.identifierTable);

        configuration = effective;

        return true;
    }
    catch (const std::exception&) {
        error = "cannot load provisioning startup configuration";
        return false;
    }
}

// ---------------------------------------------------------------------------
//  Private Class Members
// ---------------------------------------------------------------------------

/* Computes HMAC-SHA256 using the existing common SHA256 implementation. */

std::array<uint8_t, 32U> Provisioning::authenticate(const uint8_t* data, size_t length, const std::string& password)
{
    std::array<uint8_t, 64U> key {};
    if (password.size() > key.size()) {
        edac::SHA256 hash;
        hash.buffer(reinterpret_cast<const uint8_t*>(password.data()), password.size(), key.data());
    } else {
        std::copy(password.begin(), password.end(), key.begin());
    }

    // prepare the inner and outer pads for HMAC-SHA256 computation
    std::array<uint8_t, 64U> innerPad {};
    std::array<uint8_t, 64U> outerPad {};
    for (size_t i = 0U; i < key.size(); ++i) {
        innerPad[i] = key[i] ^ 0x36U;
        outerPad[i] = key[i] ^ 0x5CU;
    }

    // compute the inner hash by processing the inner pad followed by the data
    std::array<uint8_t, 32U> inner {};
    edac::SHA256 innerHash;
    innerHash.processBytes(innerPad.data(), innerPad.size());
    innerHash.processBytes(data, length);
    innerHash.finish(inner.data());

    // compute the outer hash by processing the outer pad followed by the inner hash result
    std::array<uint8_t, 32U> result {};
    edac::SHA256 outerHash;
    outerHash.processBytes(outerPad.data(), outerPad.size());
    outerHash.processBytes(inner.data(), inner.size());
    outerHash.finish(result.data());

    return result;
}

/* Compares authentication values without a content-dependent early exit. */

bool Provisioning::authentic(const uint8_t* data, size_t length, const std::string& password)
{
    if (length < 32U)
        return false;

    // compute the expected authentication value for the data excluding the last 32 bytes (the provided HMAC)
    const auto expected = authenticate(data, length - 32U, password);

    // compare the expected authentication value with the provided HMAC in a constant-time manner
    uint8_t difference = 0U;
    for (size_t i = 0U; i < expected.size(); ++i)
        difference |= expected[i] ^ data[length - 32U + i];

    return difference == 0U;
}

/* Rejects unsupported executable identifiers. */

bool Provisioning::validType(provisioning::PeerType type)
{
    return type == provisioning::PeerType::HOST || type == provisioning::PeerType::BRIDGE || type == provisioning::PeerType::PATCH;
}

/* Parses a finite identifier-table field completely, without accepting suffixes. */

bool Provisioning::number(const std::string& field, double& value)
{
    std::istringstream stream(field);
    stream >> value;
    if (!stream || !std::isfinite(value))
        return false;

    stream >> std::ws;

    return stream.eof();
}

/* Checks envelope bounds and status invariants without copying or authenticating assets. */

bool Provisioning::validBundle(const Bundle& bundle)
{
    if (!validType(bundle.type) || bundle.peerId == 0U || bundle.peerId > 999999999U ||
        static_cast<uint8_t>(bundle.status) > static_cast<uint8_t>(Status::UNAVAILABLE))
        return false;

    // check that the configuration and identifier table sizes do not exceed the maximum allowed bundle size
    if (bundle.configuration.size() > MAX_BUNDLE_SIZE - BUNDLE_HEADER_SIZE - 32U ||
        bundle.identifierTable.size() > MAX_BUNDLE_SIZE - BUNDLE_HEADER_SIZE - 32U - bundle.configuration.size())
        return false;

    // check that the bundle status and associated fields are consistent with the expected invariants
    if ((bundle.status == Status::BUNDLE && bundle.configuration.empty()) ||
        (bundle.status != Status::BUNDLE && (!bundle.configuration.empty() || !bundle.identifierTable.empty())))
        return false;

    return true;
}

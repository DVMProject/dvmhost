// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Converged FNE Software
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Bryan Biedenkapp, N2PLL
 * 
 */
#include "fne/Defines.h"
#include "fne/network/ProvisioningStore.h"

#include <cerrno>
#include <fstream>
#include <limits>
#include <sstream>
#include <sys/stat.h>

using namespace network;

// ---------------------------------------------------------------------------
//  Public Class Members
// ---------------------------------------------------------------------------

/* Initializes a new instance of the ProvisioningStore class. */

ProvisioningStore::ProvisioningStore(const std::string& filePath, bool enabled) :
    m_filePath(filePath),
    m_enabled(enabled)
{
    /* stub */
}

/* Test whether provisioning is explicitly enabled. */

bool ProvisioningStore::enabled() const
{
    return m_enabled;
}

/* Load the active immutable configuration and assets for a peer. */

bool ProvisioningStore::load(uint32_t peerId, provisioning::Bundle& bundle, std::string& error) const
{
    error.clear();

    // check if provisioning is enabled and the peer ID is valid
    if (!enabled() || peerId == 0U || peerId > 999999999U) {
        error = "Provisioning is disabled or peer identity is invalid";
        return false;
    }

    // check if the provisioning storage directory exists and is accessible
    struct stat directory {};
    if (stat(m_filePath.c_str(), &directory) != 0 || (directory.st_mode & S_IFDIR) == 0) {
        error = "Provisioning storage directory is unavailable";
        return false;
    }

    // construct the path to the peer-specific provisioning directory and read the active revision pointer
    const std::string peerPath = m_filePath + "/" + std::to_string(peerId);
    uint32_t revision = 0U;
    if (!readRevision(peerPath + "/active", revision, error) || revision == 0U)
        return false;

    const std::string revisionPath = peerPath + "/" + std::to_string(revision);

    // read and validate the provisioning manifest for the selected revision
    std::string manifestText;
    provisioning::Bundle candidate;
    candidate.peerId = peerId;
    candidate.revision = revision;

    try {
        yaml::Node manifest;

        // read and parse the manifest YAML file
        if (!readFile(revisionPath + "/manifest.yml", 4096U, manifestText) || !yaml::Parse(manifest, manifestText) || !manifest.isMap() ||
            manifest["version"].as<std::string>("") != "1" || manifest["peerId"].as<std::string>("") != std::to_string(peerId) ||
            manifest["revision"].as<std::string>("") != std::to_string(revision)) {
            error = "Invalid provisioning manifest";
            return false;
        }

        // determine the peer type from the manifest and set it in the candidate bundle
        const std::string type = manifest["peerType"].as<std::string>("");
        if (type == "host")
            candidate.type = provisioning::PeerType::HOST;
        else if (type == "bridge")
            candidate.type = provisioning::PeerType::BRIDGE;
        else if (type == "patch")
            candidate.type = provisioning::PeerType::PATCH;
        else {
            error = "Unsupported provisioning peer type";
            return false;
        }
    }
    catch (const std::exception&) {
        error = "Invalid provisioning manifest";
        return false;
    }

    // read the configuration and identifier table assets for the candidate bundle
    const size_t assetLimit = provisioning::MAX_BUNDLE_SIZE - provisioning::BUNDLE_HEADER_SIZE - 32U;
    if (!readFile(revisionPath + "/config.yml", assetLimit, candidate.configuration) ||
        (candidate.type == provisioning::PeerType::HOST && !readFile(revisionPath + "/iden_table.dat", assetLimit - candidate.configuration.size(), candidate.identifierTable))) {
        error = "Cannot read provisioning assets";
        return false;
    }

    if (!provisioning::Provisioning::validate(candidate, error))
        return false;

    bundle = std::move(candidate);

    return true;
}

// ---------------------------------------------------------------------------
//  Private Class Members
// ---------------------------------------------------------------------------

/* Read a bounded asset from the externally maintained storage directory. */

bool ProvisioningStore::readFile(const std::string& filePath, size_t maximum, std::string& contents)
{
    std::ifstream file(filePath, std::ios::binary | std::ios::ate);
    if (!file)
        return false;

    const auto length = file.tellg();
    if (length <= 0 || static_cast<uint64_t>(length) > maximum)
        return false;

    std::string candidate(static_cast<size_t>(length), '\0');

    file.seekg(0);
    if (!file.read(&candidate[0U], candidate.size()))
        return false;

    contents = std::move(candidate);

    return true;
}

/* Read an atomically published numeric active revision pointer. */

bool ProvisioningStore::readRevision(const std::string& filePath, uint32_t& revision, std::string& error)
{
    struct stat info {};
    if (stat(filePath.c_str(), &info) != 0) {
        if (errno == ENOENT) {
            revision = 0U;
            return true;
        }
        error = "Cannot inspect active provisioning revision";
        return false;
    }

    // read the contents of the active revision file into a string
    std::string contents;
    if (!readFile(filePath, 11U, contents)) {
        error = "Invalid active provisioning revision";
        return false;
    }

    std::istringstream stream(contents);
    uint64_t value = 0U;
    stream >> value;
    if (!stream || value == 0U || value > std::numeric_limits<uint32_t>::max()) {
        error = "Invalid active provisioning revision";
        return false;
    }

    stream >> std::ws;
    if (!stream.eof()) {
        error = "Invalid active provisioning revision";
        return false;
    }

    revision = static_cast<uint32_t>(value);

    return true;
}

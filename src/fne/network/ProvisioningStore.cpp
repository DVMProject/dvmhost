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

/* Load configuration and assets directly from a peer directory. */

bool ProvisioningStore::load(uint32_t peerId, provisioning::PeerType type, provisioning::Bundle& bundle, std::string& error) const
{
    error.clear();

    // check if provisioning is enabled and the peer ID is valid
    if (!enabled() || peerId == 0U || peerId > 999999999U) {
        error = "provisioning is disabled or peer identity is invalid";
        return false;
    }

    // check if the provisioning storage directory exists and is accessible
    struct stat directory {};
    if (stat(m_filePath.c_str(), &directory) != 0 || (directory.st_mode & S_IFDIR) == 0) {
        error = "provisioning storage directory is unavailable";
        return false;
    }

    const std::string peerPath = m_filePath + "/" + std::to_string(peerId);
    const std::string configurationPath = peerPath + "/config.yml";
    struct stat configurationInfo {};
    if (stat(configurationPath.c_str(), &configurationInfo) != 0) {
        if (errno != ENOENT)
            error = "cannot inspect provisioning configuration";

        return false;
    }

    provisioning::Bundle candidate;
    candidate.peerId = peerId;
    candidate.type = type;

    const size_t assetLimit = provisioning::MAX_BUNDLE_SIZE - provisioning::BUNDLE_HEADER_SIZE - 32U;
    if (!readFile(configurationPath, assetLimit, candidate.configuration)) {
        error = "cannot read provisioning configuration";
        return false;
    }

    const std::string identifierPath = peerPath + "/iden_table.dat";
    struct stat identifierInfo {};
    if (stat(identifierPath.c_str(), &identifierInfo) == 0) {
        if (!readFile(identifierPath, assetLimit - candidate.configuration.size(), candidate.identifierTable)) {
            error = "cannot read provisioning identifier table";
            return false;
        }
    } else if (errno != ENOENT || type == provisioning::PeerType::HOST) {
        error = "cannot read provisioning identifier table";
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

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
 * @file ProvisioningStore.h
 * @ingroup fne_network
 */
#if !defined(__PROVISIONING_STORE_H__)
#define __PROVISIONING_STORE_H__

#include "common/network/Provisioning.h"

#include <string>

namespace network
{
    // ---------------------------------------------------------------------------
    //  Class Declaration
    // ---------------------------------------------------------------------------

    /**
     * @brief Loads peer configurations maintained by an external management tool.
     * @ingroup fne_network
     */
    class ProvisioningStore {
    public:
        /**
         * @brief Initializes a new instance of the ProvisioningStore class.
         * @param filePath Existing private directory; a dot selects the working directory.
         * @param enabled Explicit provisioning enable flag.
         */
        ProvisioningStore(const std::string& filePath, bool enabled);

        /**
         * @brief Test whether provisioning is explicitly enabled.
         * @return The configured provisioning enable flag.
         */
        bool enabled() const;
        /**
         * @brief Load configuration and assets directly from a peer directory.
         * @param peerId Assigned peer identity.
         * @param type Executable profile used to validate the assets.
         * @param[out] bundle Validated assets; unchanged on failure.
         * @param[out] error Failure reason without contents; empty means no assignment exists.
         * @return True if the configuration and assets were loaded and validated.
         */
        bool load(uint32_t peerId, provisioning::PeerType type, provisioning::Bundle& bundle, std::string& error) const;

    private:
        std::string m_filePath;
        bool m_enabled;

        /**
         * @brief Read a bounded asset from the externally maintained storage directory.
         * @param filePath Complete local path to read.
         * @param maximum Maximum accepted file size in bytes.
         * @param[out] contents File contents on success.
         * @return True if a nonempty file was read completely within the limit.
         */
        static bool readFile(const std::string& filePath, size_t maximum, std::string& contents);

    };
} // namespace network

#endif // __PROVISIONING_STORE_H__

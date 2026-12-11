// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Digital Voice Modem - Common Library
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2026 Bryan Biedenkapp, N2PLL
 * 
 */
/**
 * @file Provisioning.h
 * @ingroup network_core
 */
#if !defined(__PROVISIONING_H__)
#define __PROVISIONING_H__

#include "common/Defines.h"
#include "common/yaml/Yaml.h"

#include <array>
#include <string>
#include <vector>

namespace network
{
    namespace provisioning
    {
        // ---------------------------------------------------------------------------
        //  Constants
        // ---------------------------------------------------------------------------

        /**
         * @addtogroup network_core
         * @{
         */

        /**
         * @brief Maximum complete bundle size in bytes, including authentication.
         */
        const uint32_t MAX_BUNDLE_SIZE = 8U * 1024U * 1024U;
        /**
         * @brief Fixed authenticated request size in bytes.
         */
        const uint32_t REQUEST_SIZE = 68U;
        /**
         * @brief Fixed bundle header size in bytes, before assets and authentication.
         */
        const uint32_t BUNDLE_HEADER_SIZE = 40U;
        /**
         * @brief Version of the provisioning envelope and ownership contract.
         */
        const uint8_t VERSION = 1U;

        /**
         * @brief Supported managed executables.
         * @ingroup network_core
         */
        enum class PeerType : uint8_t {
            HOST = 1U,                          //!< Modem host; requires an independent identifier table.
            BRIDGE = 2U,                        //!< Audio/protocol bridge.
            PATCH = 3U                          //!< Network patch.
        };

        /**
         * @brief Authenticated provisioning response status.
         * @ingroup network_core
         */
        enum class Status : uint8_t {
            BUNDLE = 0U,                        //!< Complete published configuration.
            UNCHANGED = 1U,                     //!< Requested revision is still current; assets omitted.
            UNASSIGNED = 2U,                    //!< No published bundle for the authorized peer.
            INCOMPATIBLE = 3U,                  //!< Assigned executable type differs from the request.
            UNAVAILABLE = 4U                    //!< Published configuration could not be loaded.
        };

        /** @} */

        // ---------------------------------------------------------------------------
        //  Structure Declaration
        // ---------------------------------------------------------------------------

        /**
         * @brief One authenticated bootstrap request.
         * @ingroup network_core
         */
        struct DVM_COMMON_API Request {
            uint32_t peerId = 0U;               //!< Bootstrap identity; must match the FNE frame peer ID.
            PeerType type = PeerType::HOST;     //!< Requested executable type.
            uint32_t revision = 0U;             //!< Cached revision, or zero for a full download.

            std::array<uint8_t, 16U> nonce {};  //!< Fresh random transaction challenge.
            uint32_t timestamp = 0U;            //!< Request creation time, seconds since Unix epoch.
        };

        // ---------------------------------------------------------------------------
        //  Structure Declaration
        // ---------------------------------------------------------------------------

        /**
         * @brief A complete per-peer publication or an authenticated status.
         * @ingroup network_core
         */
        struct DVM_COMMON_API Bundle {
            uint32_t peerId = 0U;               //!< Assigned bootstrap identity.
            PeerType type = PeerType::HOST;     //!< Assigned executable type.
            uint32_t revision = 0U;             //!< Nonzero immutable publication revision.
            Status status = Status::BUNDLE;     //!< Response outcome.

            std::string configuration;          //!< Operational YAML, without bootstrap-owned network fields.
            std::string identifierTable;        //!< Independent host identifier table; empty for bridge/patch.
        };

        // ---------------------------------------------------------------------------
        //  Structure Declaration
        // ---------------------------------------------------------------------------

        /**
         * @brief Connection settings owned exclusively by the local bootstrap.
         * @ingroup network_core
         */
        struct DVM_COMMON_API BootstrapOptions {
            std::string address;                //!< FNE address.
            uint16_t metadataPort = 0U;         //!< FNE metadata UDP port, normally traffic port plus one.
            uint16_t localPort = 0U;            //!< Temporary local UDP port; zero selects an ephemeral port.

            uint32_t peerId = 0U;               //!< Provisioned peer identity.
            PeerType type = PeerType::HOST;     //!< Local executable type.
            std::string password;               //!< Peer ACL password; never logged.

            std::vector<uint8_t> presharedKey;  //!< Optional transport key; empty or exactly 32 bytes.

            uint32_t revision = 0U;             //!< Cached revision, zero if no usable cache exists.
            uint32_t timeoutMs = 30000U;        //!< Per-attempt timeout in milliseconds.
            uint8_t attempts = 3U;              //!< Maximum whole-transaction attempts, from one through five.
        };

        // ---------------------------------------------------------------------------
        //  Class Declaration
        // ---------------------------------------------------------------------------

        /**
         * @brief Implements the one-shot peer bootstrap protocol and managed configuration ownership.
         * @ingroup network_core
         */
        class DVM_COMMON_API Provisioning {
        public:
            /**
             * @brief Encode and authenticate a request.
             * @param request Valid request fields.
             * @param password Nonempty peer password.
             * @param[out] data Encoded request, cleared on failure.
             * @return True if encoding succeeded.
             */
            static bool encodeRequest(const provisioning::Request& request, const std::string& password, std::vector<uint8_t>& data);
            /**
             * @brief Encode and authenticate a request into caller-owned storage.
             * @param request Valid request fields.
             * @param password Nonempty peer password.
             * @param[out] data Buffer receiving provisioning::REQUEST_SIZE bytes; unchanged on failure.
             * @param length Available buffer bytes, at least provisioning::REQUEST_SIZE.
             * @return True if encoding succeeded.
             */
            static bool encodeRequest(const provisioning::Request& request, const std::string& password, uint8_t* data, size_t length);
            /**
             * @brief Authenticate and decode a request without mutating output on failure.
             * @param[in] data Request bytes.
             * @param length Available bytes.
             * @param password Peer password.
             * @param now Current Unix time in seconds; permits 60 seconds of clock skew.
             * @param[out] request Validated request.
             * @return True if the request is authentic, current, and well formed.
             */
            static bool decodeRequest(const uint8_t* data, size_t length, const std::string& password, uint32_t now, provisioning::Request& request);

            /**
             * @brief Encode a bundle or status, binding it to the requesting nonce.
             * @param bundle Response fields.
             * @param nonce Request challenge.
             * @param password Nonempty peer authentication password.
             * @param[out] data Complete envelope, cleared on failure.
             * @return True on success.
             */
            static bool encodeBundle(const provisioning::Bundle& bundle, const std::array<uint8_t, 16U>& nonce, const std::string& password, std::vector<uint8_t>& data);
            /**
             * @brief Encode a nonce-bound bundle into an owned byte array.
             * @param bundle Response fields.
             * @param nonce Request challenge.
             * @param password Nonempty peer authentication password.
             * @param[out] data Complete envelope; ownership passes to the caller, reset on failure.
             * @param[out] length Encoded envelope length in bytes, zero on failure.
             * @return True on success.
             */
            static bool encodeBundle(const provisioning::Bundle& bundle, const std::array<uint8_t, 16U>& nonce, const std::string& password, UInt8Array& data, size_t& length);
            /**
             * @brief Authenticate and decode a complete bundle without mutating output on failure.
             * @param[in] data Reassembled bytes.
             * @param length Available bytes.
             * @param nonce Expected request challenge.
             * @param password Nonempty peer authentication password.
             * @param[out] bundle Validated envelope fields.
             * @return True on success; operational asset validation remains separate.
             */
            static bool decodeBundle(const uint8_t* data, size_t length, const std::array<uint8_t, 16U>& nonce, const std::string& password, provisioning::Bundle& bundle);

            /**
             * @brief Validate managed YAML ownership and identifier-table structure.
             * @param bundle Full publication to validate.
             * @param[out] error Concise failure reason, without configuration content.
             * @return True if structural and ownership checks pass; hardware validation is not performed.
             */
            static bool validate(const provisioning::Bundle& bundle, std::string& error);

            /**
             * @brief Build effective settings while preserving local bootstrap-owned network fields.
             * @param bundle Valid full publication.
             * @param bootstrap Local configuration with a network mapping.
             * @param identifierPath Locally selected host identifier-table destination; required for hosts.
             * @param[out] effective Configuration to consume after assets have been staged.
             * @param[out] error Failure reason.
             * @return True if configuration composition succeeded.
             */
            static bool compose(const provisioning::Bundle& bundle, const yaml::Node& bootstrap, const std::string& identifierPath, yaml::Node& effective, std::string& error);

            /**
             * @brief Perform a synchronous one-shot metadata transaction, with bounded whole-request retries.
             * @param options Local connection and retry settings.
             * @param[out] bundle Authenticated response, unchanged on transport/validation failure.
             * @param[out] error Failure reason; no credentials or payloads.
             * @return True for an authenticated response, including non-BUNDLE status responses.
             */
            static bool fetch(const provisioning::BootstrapOptions& options, provisioning::Bundle& bundle, std::string& error);

        private:
            /**
             * @brief Compute HMAC-SHA256 for one bounded envelope.
             * @param[in] data Envelope bytes before the authentication tag.
             * @param length Number of bytes to authenticate.
             * @param password Peer authentication password.
             * @return The 32-byte authentication tag.
             */
            static std::array<uint8_t, 32U> authenticate(const uint8_t* data, size_t length, const std::string& password);
            /**
             * @brief Verify an envelope's trailing authentication tag.
             * @param[in] data Complete envelope bytes.
             * @param length Available bytes including the authentication tag.
             * @param password Expected authentication key.
             * @return True if the tag matches without a content-dependent early exit.
             */
            static bool authentic(const uint8_t* data, size_t length, const std::string& password);

            /**
             * @brief Check the supported executable identifiers.
             * @param type Executable identifier to inspect.
             * @return True for host, bridge, or patch.
             */
            static bool validType(provisioning::PeerType type);

            /**
             * @brief Check envelope identity, asset size limits, and status invariants.
             * @param bundle Envelope to inspect without allocating another copy.
             * @return True if the envelope is structurally valid.
             */
            static bool validBundle(const provisioning::Bundle& bundle);

            /**
             * @brief Parse a complete finite identifier-table numeric field.
             * @param field Textual CSV field.
             * @param[out] value Parsed value on success.
             * @return True if the entire field is a finite number.
             */
            static bool number(const std::string& field, double& value);
        };
    } // namespace provisioning
} // namespace network

#endif // __PROVISIONING_H__

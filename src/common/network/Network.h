// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Digital Voice Modem - Common Library
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2017-2026 Bryan Biedenkapp, N2PLL
 *
 */
/**
 * @file Network.h
 * @ingroup network_core
 * @file Network.cpp
 * @ingroup network_core
 */
#if !defined(__NETWORK_H__)
#define __NETWORK_H__

#include "common/Defines.h"
#include "common/network/BaseNetwork.h"
#include "common/network/RTPHeader.h"
#include "common/network/RTPFNEHeader.h"
#include "common/network/PacketBuffer.h"
#include "common/network/Provisioning.h"
#include "common/lookups/RadioAliasLookup.h"
#include "common/lookups/RadioIdLookup.h"
#include "common/lookups/TalkgroupRulesLookup.h"
#include "common/p25/kmm/KeysetItem.h"

#include <string>
#include <cstdint>
#include <functional>
#include <atomic>
#include <utility>
#include <unordered_map>

namespace network
{
    // ---------------------------------------------------------------------------
    //  Structure Declaration
    // ---------------------------------------------------------------------------

    /**
     * @brief This structure represents a peer metadata.
     * @ingroup network_core
     */
    struct PeerMetadata {
        /** @name Identity and Frequency */
        std::string identity;                   //!< Peer Identity
        uint32_t rxFrequency;                   //!< Peer Rx Frequency
        uint32_t txFrequency;                   //!< Peer Tx Frequency
        /** @} */

        /** @name System Info */
        uint32_t power;                         //!< Peer Tx Power (W)
        float latitude;                         //!< Location Latitude (decmial notation)
        float longitude;                        //!< Location Longitude (decmial notation)
        int height;                             //!< Height (M)
        std::string location;                   //!< Textual Location
        uint16_t dmrNetId;                      //!< DMR Network ID
        uint32_t netId;                         //!< Network ID
        uint32_t sysId;                         //!< System ID
        uint8_t rfssId;                         //!< RFSS ID
        uint8_t siteId;                         //!< Site ID
        /** @} */

        /** @name Channel Data */
        float txOffsetMhz;                      //!< Tx Offset (MHz)
        float chBandwidthKhz;                   //!< Channel Bandwidth (kHz)
        uint8_t channelId;                      //!< Channel ID
        uint32_t channelNo;                     //!< Channel Number
        /** @} */

        /** @name RCON */
        std::string restApiPassword;            //!< REST API Password
        uint16_t restApiPort;                   //!< REST API Port
        /** @} */

        /** @name Flags */
        bool isConventional;                    //!< Flag indicating peer is a conventional peer.
        /** @} */
    };

    // ---------------------------------------------------------------------------
    //  Structure Declaration
    // ---------------------------------------------------------------------------

    /**
     * @brief Represents high availiability IP address data.
     * @ingroup network_core
     */
    struct PeerHAIPEntry {
    public:
        /**
         * @brief Initializes a new instance of the PeerHAIPEntry class
         */
        PeerHAIPEntry() :
            masterAddress(),
            masterPort(TRAFFIC_DEFAULT_PORT)
        {
            /* stub **/
        }

        /**
         * @brief Initializes a new instance of the PeerHAIPEntry class
         * @param address Master IP Address.
         * @param port Master Port.
         */
        PeerHAIPEntry(std::string address, uint16_t port) :
            masterAddress(address),
            masterPort(port)
        {
            /* stub */
        }

        /**
         * @brief Equals operator. Copies this PeerHAIPEntry to another PeerHAIPEntry.
         * @param data Instance of PeerHAIPEntry to copy.
         */
        PeerHAIPEntry& operator=(const PeerHAIPEntry& data)
        {
            if (this != &data) {
                masterAddress = data.masterAddress;
                masterPort = data.masterPort;
            }

            return *this;
        }

    public:
        std::string masterAddress;  //!< Master IP Address.
        uint16_t masterPort;        //!< Master Port.
    };

    // ---------------------------------------------------------------------------
    //  Constants
    // ---------------------------------------------------------------------------

    #define DEFAULT_RETRY_TIME 10U // 10 seconds
    #define DUPLICATE_CONN_RETRY_TIME 3600U // 60 minutes

    #define MAX_RETRY_BEFORE_RECONNECT 4U
    #define MAX_RETRY_HA_RECONNECT 2U
    #define MAX_RETRY_DUP_RECONNECT 2U

    // ---------------------------------------------------------------------------
    //  Class Declaration
    // ---------------------------------------------------------------------------

    /**
     * @brief Implements the core peer networking logic.
     * @ingroup network_core
     */
    class DVM_COMMON_API Network : public BaseNetwork {
    public:
        /**
         * @brief Receive packet preprocessing result.
         * @ingroup network_core
         */
        enum class RX_PACKET_PREPROCESS_RESULT : uint8_t {
            ACCEPT, //!< Continue normal receive stream processing.
            DROP    //!< Discard the packet without changing receive stream state.
        };

        /**
         * @brief Protocol receive packet preprocessor callback.
         * @param data Pointer to the packet data.
         * @param length Length of the packet data.
         * @param streamId Stream ID.
         * @param rxStreamId Receive stream ID.
         */
        using RxPacketPreprocessor = std::function<RX_PACKET_PREPROCESS_RESULT(const uint8_t* data, uint32_t length, uint32_t streamId, uint32_t rxStreamId)>;
        /**
         * @brief Callback for ICC commands that include a slot number.
         * @param command ICC command.
         * @param dstId Destination ID.
         * @param slotNo Slot number.
         * @param peerId Peer ID.
         * @param ssrc RTP SSRC.
         * @param streamId Stream ID.
         */
        using ICCSlotCallback = std::function<void(NET_ICC::ENUM command, uint32_t dstId, uint8_t slotNo, uint32_t peerId, uint32_t ssrc, uint32_t streamId)>;
        /**
         * @brief Callback for ICC commands that do not include a slot number.
         * @param command ICC command.
         * @param dstId Destination ID.
         * @param peerId Peer ID.
         * @param ssrc RTP SSRC.
         * @param streamId Stream ID.
         */
        using ICCCallback = std::function<void(NET_ICC::ENUM command, uint32_t dstId, uint32_t peerId, uint32_t ssrc, uint32_t streamId)>;
        /**
         * @brief Callback for key responses.
         * @param ki Key item.
         * @param algId Algorithm ID.
         * @param keyLength Key length.
         */
        using KeyResponseCallback = std::function<void(p25::kmm::KeyItem ki, uint8_t algId, uint8_t keyLength)>;
        /** @brief Replica callback preserving the upstream keyset and its wrapping indicator. */
        using KeysetResponseCallback = std::function<void(p25::kmm::KeysetItem keys, bool wrapped)>;
        /**
         * @brief Callback for KEK key responses.
         * @param rsi RSI.
         * @param ki Key item.
         * @param algId Algorithm ID.
         * @param keyLength Key length.
         */
        using KEKKeyResponseCallback = std::function<void(uint32_t rsi, p25::kmm::KeyItem ki, uint8_t algId, uint8_t keyLength)>;

        /**
         * @brief Completion callback for a provisioning transaction, invoked by clock().
         * @param bundle Authenticated response when error is empty; otherwise unused. Valid only during the callback.
         * @param error Empty for an authenticated response (inspect its status), or a local failure reason.
         */
        using ProvisioningResponseCallback = std::function<void(const provisioning::Bundle& bundle, const std::string& error)>;

        /**
         * @brief Initializes a new instance of the Network class.
         * @param address Network Hostname/IP address to connect to.
         * @param port Network port number.
         * @param localPort Local network port number to bind to.
         * @param peerId Unique ID on the network.
         * @param password Network authentication password.
         * @param duplex Flag indicating full-duplex operation.
         * @param debug Flag indicating whether network debug is enabled.
         * @param dmr Flag indicating whether DMR is enabled.
         * @param p25 Flag indicating whether P25 is enabled.
         * @param nxdn Flag indicating whether NXDN is enabled.
         * @param analog Flag indicating whether analog is enabled.
         * @param slot1 Flag indicating whether DMR slot 1 is enabled for network traffic.
         * @param slot2 Flag indicating whether DMR slot 2 is enabled for network traffic.
         * @param allowActivityTransfer Flag indicating that the system activity logs will be sent to the network.
         * @param allowDiagnosticTransfer Flag indicating that the system diagnostic logs will be sent to the network.
         * @param updateLookup Flag indicating that the system will accept radio ID and talkgroup ID lookups from the network.
         * @param disallowUnitToUnit Flag indicating that network unit-to-unit traffic will be discarded.
         */
        Network(const std::string& address, uint16_t port, uint16_t localPort, uint32_t peerId, const std::string& password,
            bool duplex, bool debug, bool dmr, bool p25, bool nxdn, bool analog, bool slot1, bool slot2, 
            bool allowActivityTransfer, bool allowDiagnosticTransfer, bool updateLookup, bool saveLookup, bool disallowUnitToUnit = false);
        /**
         * @brief Finalizes a instance of the Network class.
         */
        ~Network() override;

        /**
         * @brief Writes a grant request unless unit-to-unit network traffic is disabled.
         * @param mode DVM protocol mode requesting the grant.
         * @param srcId Source subscriber ID.
         * @param dstId Destination subscriber or talkgroup ID.
         * @param slot DMR slot number, or zero for protocols without slots.
         * @param unitToUnit Flag indicating an individual-call grant request.
         * @param serviceOptions Protocol service-options octet for the requested grant.
         * @return True if the request was written; otherwise false.
         */
        bool writeGrantReq(const uint8_t mode, const uint32_t srcId, const uint32_t dstId,
            const uint8_t slot, const bool unitToUnit, const uint8_t serviceOptions);

        /**
         * @brief Releases a grant previously assigned by the connected FNE.
         * @param mode DVM protocol mode owning the grant.
         * @param srcId Source subscriber ID.
         * @param dstId Destination subscriber or talkgroup ID.
         * @param slot DMR or P25 Phase 2 slot number, or zero when not applicable.
         * @param unitToUnit Flag indicating an individual-call grant.
         * @param failed Flag indicating local RF grant commit failed.
         * @return True if the release was written; otherwise false.
         */
        bool writeGrantRelease(const uint8_t mode, const uint32_t srcId, const uint32_t dstId,
            const uint8_t slot, const bool unitToUnit, const bool failed = false);

        /**
         * @brief Determines whether the connected FNE can currently own grant decisions.
         * @return True when the authenticated network session is running; otherwise false.
         */
        bool hasGrantAuthority() const;

        /**
         * @brief Send one authenticated provisioning request to the master's metadata port.
         *  Call after enable(true) and open(), before login or while running. Drive receipt and timeout
         *  with clock() on the same thread. Pre-login registration pauses while the request is pending.
         * @param type Executable type requesting configuration.
         * @param timeoutMs Total transaction timeout in milliseconds, from 1 through 120000.
         * @return True after a request was sent; false for invalid state, an overlapping request, or send failure.
         */
        bool writeProvisioningRequest(provisioning::PeerType type, uint32_t timeoutMs = 30000U);
        /**
         * @brief Cancel pending reassembly without invoking the completion callback.
         * Also called by close(), open(), and enable(false). Use on the network's clock thread.
         */
        void cancelProvisioning();
        /**
         * @brief Determine whether a provisioning response is still outstanding.
         * @return True while an explicitly requested transaction is pending.
         */
        bool hasPendingProvisioning() const { return m_provisioningStreamId != 0U; }
        /**
         * @brief Install the provisioning completion callback.
         * The callback may start a new request; transaction state is cleared before invocation.
         * @param callback Response/error callback, or empty to disable notification. Use on the network's clock thread.
         */
        void setProvisioningResponseCallback(ProvisioningResponseCallback&& callback) { m_provisioningResponseCallback = std::move(callback); }

        /**
         * @brief Resets the DMR ring buffer for the given slot.
         * @param slotNo DMR slot ring buffer to reset.
         */
        void resetDMR(uint32_t slotNo) override;
        /**
         * @brief Resets the P25 ring buffer.
         */
        void resetP25() override;
        /**
         * @brief Resets the P25 Phase 2 ring buffer.
         */
        void resetP25P2(uint32_t slotNo) override;
        /**
         * @brief Resets the NXDN ring buffer.
         */
        void resetNXDN() override;
        /**
         * @brief Resets the analog ring buffer.
         */
        void resetAnalog() override;
        
        /**
         * @brief Sets the instances of the Radio ID and Talkgroup ID lookup tables.
         * @param ridLookup Radio ID Lookup Table Instance
         * @param tidLookup Talkgroup Rules Lookup Table Instance
         */
        void setLookups(lookups::RadioIdLookup* ridLookup, lookups::TalkgroupRulesLookup* tidLookup);
        /**
         * @brief Sets the instance of the Radio Alias lookup table.
         * @param ridAliasLookup Radio Alias Lookup Table Instance.
         */
        void setRadioAliasLookups(lookups::RadioAliasLookup* ridAliasLookup);

        /**
         * @brief Sets metadata configuration settings from the modem.
         * @param identity Peer Identity.
         * @param rxFrequency Rx Frequency (Informational Only).
         * @param txFrequency Tx Frequency (Informational Only).
         * @param txOffsetMhz Tx Offset in MHz (Informational Only).
         * @param chBandwidthKhz Channel Bandwidth in kHz (Informational Only).
         * @param channelId Channel ID (Informational Only).
         * @param channelNo Channel Number (Informational Only).
         * @param power RF Power Level (Informational Only).
         * @param latitude Geographic Latitude (Informational Only).
         * @param longitude Geographic Longitude (Informational Only).
         * @param height Station Height in Meters (Informational Only).
         * @param location Textual Location (Informational Only).
         * @param dmrNetId DMR Network ID (Informational Only).
         * @param netId Network ID (Informational Only).
         * @param sysId System ID (Informational Only).
         * @param rfssId RFSS ID (Informational Only).
         * @param siteId Site ID (Informational Only).
         */
        void setMetadata(const std::string& identity, uint32_t rxFrequency, uint32_t txFrequency, float txOffsetMhz, float chBandwidthKhz,
            uint8_t channelId, uint32_t channelNo, uint32_t power, float latitude, float longitude, int height, const std::string& location,
            uint16_t dmrNetId, uint32_t netId, uint32_t sysId, uint8_t rfssId, uint8_t siteId);
        /**
         * @brief Sets REST API configuration settings from the modem.
         * @param password REST API Password.
         * @param port REST API Port.
         */
        void setRESTAPIData(const std::string& password, uint16_t port);
        /**
         * @brief Sets a flag indicating whether the conventional option is sent to the FNE.
         * @param conv Flag indicating conventional operation.
         */
        void setConventional(bool conv) { m_metadata->isConventional = conv; }
        /**
         * @brief Sets endpoint preshared encryption key.
         * @param presharedKey Encryption preshared key for networking.
         */
        void setPresharedKey(const uint8_t* presharedKey);
        /**
         * @brief Sets endpoint preshared encryption key for peer key requests.
         * @param presharedKey Encryption preshared key for networking.
         */
        void setKMFPresharedKey(const uint8_t* presharedKey);

        /**
         * @brief Updates the timer by the passed number of milliseconds.
         * @param ms Number of milliseconds.
         */
        void clock(uint32_t ms) override;

        /**
         * @brief Opens connection to the network.
         * @returns bool True, if networking has started, otherwise false.
         */
        bool open() override;

        /**
         * @brief Closes connection to the network.
         */
        void close() override;

        /**
         * @brief Flag indicating if this network connection enabled.
         * @returns bool Flag indicating if this network connection enabled.
         */
        bool isEnabled() const { return m_enabled; }
        /**
         * @brief Sets flag enabling network communication.
         * @param enabled Flag indicating if this network connection enabled.
         */
        void enable(bool enabled);

        /**
         * @brief Helper to clear the duplicate connection flag.
         */
        void clearDuplicateConnFlag() { m_flaggedDuplicateConn = false; }

        /**
         * @brief Helper to set the peer connected callback.
         * @param callback 
         */
        void setPeerConnectedCallback(std::function<void()>&& callback) { m_peerConnectedCallback = callback; }
        /**
         * @brief Helper to set the peer disconnected callback.
         * @param callback 
         */
        void setPeerDisconnectedCallback(std::function<void()>&& callback) { m_peerDisconnectedCallback = callback; }

        /**
         * @brief Sets the optional DMR receive packet preprocessor.
         * @param callback Callback invoked before DMR receive stream selection, or an empty callback to disable preprocessing.
         */
        void setDMRRxPacketPreprocessor(RxPacketPreprocessor&& callback) { m_dmrRxPacketPreprocessor = callback; }
        /**
         * @brief Sets the optional P25 receive packet preprocessor.
         * @param callback Callback invoked before P25 receive stream selection, or an empty callback to disable preprocessing.
         */
        void setP25RxPacketPreprocessor(RxPacketPreprocessor&& callback) { m_p25RxPacketPreprocessor = callback; }
        /**
         * @brief Sets the optional P25 Phase 2 receive packet preprocessor.
         * @param callback Callback invoked before P25 Phase 2 receive stream selection, or an empty callback to disable preprocessing.
         */
        void setP25P2RxPacketPreprocessor(RxPacketPreprocessor&& callback) { m_p25P2RxPacketPreprocessor = callback; }
        /**
         * @brief Sets the optional NXDN receive packet preprocessor.
         * @param callback Callback invoked before NXDN receive stream selection, or an empty callback to disable preprocessing.
         */
        void setNXDNRxPacketPreprocessor(RxPacketPreprocessor&& callback) { m_nxdnRxPacketPreprocessor = callback; }
        /**
         * @brief Sets the optional analog receive packet preprocessor.
         * @param callback Callback invoked before analog receive stream selection, or an empty callback to disable preprocessing.
         */
        void setAnalogRxPacketPreprocessor(RxPacketPreprocessor&& callback) { m_analogRxPacketPreprocessor = callback; }

        /**
         * @brief Helper to set the DMR In-Call Control callback.
         * @param callback 
         */
        void setDMRICCCallback(ICCSlotCallback&& callback) { m_dmrInCallCallback = callback; }
        /**
         * @brief Helper to set the P25 In-Call Control callback.
         * @param callback 
         */
        void setP25ICCCallback(ICCCallback&& callback) { m_p25InCallCallback = callback; }
        /**
         * @brief Helper to set the P25 Phase 2 In-Call Control callback.
         * @param callback 
         */
        void setP25P2ICCCallback(ICCSlotCallback&& callback) { m_p25P2InCallCallback = callback; }
        /**
         * @brief Helper to set the NXDN In-Call Control callback.
         * @param callback 
         */
        void setNXDNICCCallback(ICCCallback&& callback) { m_nxdnInCallCallback = callback; }
        /**
         * @brief Helper to set the analog In-Call Control callback.
         * @param callback 
         */
        void setAnalogICCCallback(ICCCallback&& callback) { m_analogInCallCallback = callback; }

        /**
         * @brief Helper to set the enc. key response callback.
         * @param callback 
         */
        void setKeyResponseCallback(KeyResponseCallback&& callback) { m_keyRespCallback = callback; }
        /** @brief Install the replica keyset handler before sending upstream requests. */
        void setKeysetResponseCallback(KeysetResponseCallback&& callback) { m_keysetRespCallback = std::move(callback); }
        /** @brief Whether the current master advertised MULTI_KEY_REQ in its RPTC ACK. */
        bool supportsMultiKey() const { return m_multiKey.load(); }
        /**
         * @brief Helper to set the UKEK/LLA encryption key response callback.
         * @param callback 
         */
        void setKEKKeyResponseCallback(KEKKeyResponseCallback&& callback) { m_kekKeyRespCallback = callback; }

    public:
        /**
         * @brief Last received RTP sequence number.
         */
        DECLARE_RO_PROPERTY_PLAIN(uint16_t, pktLastSeq);

        /**
         * @brief Flag indicating that network unit-to-unit traffic is discarded.
         */
        DECLARE_RO_PROPERTY_PLAIN(bool, disallowUnitToUnit);

    protected:
        std::string m_address;
        uint16_t m_port;

        std::string m_configuredAddress;
        uint16_t m_configuredPort;

        std::vector<PeerHAIPEntry> m_haIPs;
        uint8_t m_currentHAIP;

        std::string m_password;

        bool m_enabled;

        bool m_dmrEnabled;
        bool m_p25Enabled;
        bool m_nxdnEnabled;
        bool m_analogEnabled;

        bool m_updateLookup;
        bool m_saveLookup;

        lookups::RadioIdLookup* m_ridLookup;
        lookups::TalkgroupRulesLookup* m_tidLookup;
        lookups::RadioAliasLookup* m_ridAliasLookup;

        PacketBuffer m_tgAdmissionPkt;
        uint32_t m_tgAdmissionStreamId;

        PacketBuffer m_radioAliasSyncPkt;

        PacketBuffer m_provisioningPkt;
        provisioning::Request m_provisioningRequest;
        uint32_t m_provisioningStreamId;
        uint32_t m_provisioningRemainingMs;
        sockaddr_storage m_provisioningAddress;
        ProvisioningResponseCallback m_provisioningResponseCallback;

        uint8_t* m_salt;

        uint8_t* m_kmfPresharedKey;

        bool m_initRetry;
        Timer m_retryTimer;
        uint8_t m_retryCount;
        uint8_t m_maxRetryCount;
        bool m_flaggedDuplicateConn;
        Timer m_timeoutTimer;

        uint32_t m_pingsReceived;

        uint32_t* m_rxDMRStreamId;
        uint32_t m_rxP25StreamId;
        uint32_t* m_rxP25P2StreamId;
        uint32_t m_rxNXDNStreamId;
        uint32_t m_rxAnalogStreamId;

        uint16_t m_pktSeq;
        uint32_t m_loginStreamId;

        PeerMetadata* m_metadata;
        RTPStreamMultiplex* m_mux;

        uint32_t m_remotePeerId;

        /**
         * @brief Flag indicating this peer will not perform peer ID checking and will process most incoming packets.
         */
        bool m_promiscuousPeer;
        /**
         * @brief Flag indicating this peer will not handle protocol processing internally, and will forward processing
         *  to the defined user packet handler.
         */
        bool m_userHandleProtocol;
        /**
         * @brief Flag indicating this peer will not disable networking services on a master ACL NAK.
         */
        bool m_neverDisableOnACLNAK;
        /**
         * @brief Flag indicating this peer will pass encryption keys without a preshared key set.
         */
        bool m_passKeysWithNoPresharedKey;

        /**
         * @brief Peer Connected Function Callback.
         *  (This is called once this peer connects (or reconnects) to an upstream master.)
         */
        std::function<void()> m_peerConnectedCallback;
        /**
         * @brief Peer Disconnected Function Callback.
         *  (This is called once this peer disconnects from an upstream master.)
         */
        std::function<void()> m_peerDisconnectedCallback;

        /**
         * @brief Optional DMR receive packet preprocessor.
         *  (This is called before DMR receive stream selection.)
         */
        RxPacketPreprocessor m_dmrRxPacketPreprocessor;
        /**
         * @brief Optional P25 receive packet preprocessor.
         *  (This is called before P25 receive stream selection.)
         */
        RxPacketPreprocessor m_p25RxPacketPreprocessor;
        /**
         * @brief Optional P25 Phase 2 receive packet preprocessor.
         *  (This is called before P25 Phase 2 receive stream selection.)
         */
        RxPacketPreprocessor m_p25P2RxPacketPreprocessor;
        /**
         * @brief Optional NXDN receive packet preprocessor.
         *  (This is called before NXDN receive stream selection.)
         */
        RxPacketPreprocessor m_nxdnRxPacketPreprocessor;
        /**
         * @brief Optional analog receive packet preprocessor.
         *  (This is called before analog receive stream selection.)
         */
        RxPacketPreprocessor m_analogRxPacketPreprocessor;

        /**
         * @brief DMR In-Call Control Function Callback.
         *  (This is called when the master sends a In-Call Control request.)
         */
        ICCSlotCallback m_dmrInCallCallback;
        /**
         * @brief P25 In-Call Control Function Callback.
         *  (This is called once the master sends a In-Call Control request.)
         */
        ICCCallback m_p25InCallCallback;
        /**
         * @brief P25 Phase 2 In-Call Control Function Callback.
         *  (This is called once the master sends a In-Call Control request.)
         */
        ICCSlotCallback m_p25P2InCallCallback;
        /**
         * @brief NXDN In-Call Control Function Callback.
         *  (This is called once the master sends a In-Call Control request.)
         */
        ICCCallback m_nxdnInCallCallback;
        /**
         * @brief Analog In-Call Control Function Callback.
         *  (This is called once the master sends a In-Call Control request.)
         */
        ICCCallback m_analogInCallCallback;

        /**
         * @brief Encryption Key Response Function Callback.
         *  (This is called once the master responds to a key request.)
         */
        KeyResponseCallback m_keyRespCallback;
        KeysetResponseCallback m_keysetRespCallback;
        std::atomic<bool> m_multiKey{false};
        /**
         * @brief LLA/UKEK Encryption Key Response Function Callback.
         *  (This is called once the master responds to a key KEK request.)
         */
        KEKKeyResponseCallback m_kekKeyRespCallback;

        /**
         * @brief Function pointer type for packet handlers.
         * @param network Instance of the Network class.
         * @param peerId Peer ID.
         * @param streamId Stream ID.
         * @param now Current time in milliseconds.
         * @param fneHeader RTP FNE Header.
         * @param rtpHeader RTP Header.
         * @param buffer Buffer containing the packet data.
         * @param length Length of buffer.
         * @returns bool True, if the packet was handled, otherwise false.
         */
        using PacketHandlerFunc = bool (*)(Network* network, uint32_t peerId, uint32_t streamId, uint64_t now,
            const frame::RTPFNEHeader& fneHeader, const frame::RTPHeader& rtpHeader, const uint8_t* buffer, int length);

        /**
         * @brief Implements the packet handler functions for the MetadataNetwork class.
         */
        class PacketHandler {
        public:
            /**
             * @brief Reassemble and authenticate a provisioning response from the selected metadata endpoint.
             * @param network Owning network instance; non-owning for this callback.
             * @param peerId Frame destination identity.
             * @param streamId Transaction stream identifier.
             * @param now Current Unix time in milliseconds.
             * @param fneHeader FNE routing header.
             * @param rtpHeader RTP framing header.
             * @param[in] buffer Fragment bytes valid for this callback.
             * @param length Available fragment bytes.
             * @return True if the provisioning opcode was consumed.
             */
            static bool provision(Network* network, uint32_t peerId, uint32_t streamId, uint64_t now,
                const frame::RTPFNEHeader& fneHeader, const frame::RTPHeader& rtpHeader, const uint8_t* buffer, int length);

            /**
             * @brief Handles NET_FUNC::PROTOCOL packets.
             * @param network Instance of the TrafficNetwork class.
             * @param peerId Peer ID.
             * @param streamId Stream ID.
             * @param now Current time in milliseconds.
             * @param fneHeader RTP FNE Header.
             * @param rtpHeader RTP Header.
             * @param buffer Buffer containing message to send to peer.
             * @param length Length of buffer.
             * @returns bool True, if the packet was handled, otherwise false.
             */
            static bool protocol(Network* network, uint32_t peerId, uint32_t streamId, uint64_t now,
                const frame::RTPFNEHeader& fneHeader, const frame::RTPHeader& rtpHeader, const uint8_t* buffer, int length);

            /**
             * @brief Handles NET_FUNC::MASTER packets.
             * @param network Instance of the TrafficNetwork class.
             * @param peerId Peer ID.
             * @param streamId Stream ID.
             * @param now Current time in milliseconds.
             * @param fneHeader RTP FNE Header.
             * @param rtpHeader RTP Header.
             * @param buffer Buffer containing message to send to peer.
             * @param length Length of buffer.
             * @returns bool True, if the packet was handled, otherwise false.
             */
            static bool master(Network* network, uint32_t peerId, uint32_t streamId, uint64_t now,
                const frame::RTPFNEHeader& fneHeader, const frame::RTPHeader& rtpHeader, const uint8_t* buffer, int length);

            /**
             * @brief Handles NET_FUNC::RADIO_ALIAS_SYNC packets.
             * @param network Instance of the Network class.
             * @param peerId Peer ID.
             * @param streamId Stream ID.
             * @param now Current time in milliseconds.
             * @param fneHeader RTP FNE Header.
             * @param rtpHeader RTP Header.
             * @param buffer Buffer containing the received message.
             * @param length Length of buffer.
             * @returns bool True, if packet processing should stop, otherwise false.
             */
            static bool radioAliasSync(Network* network, uint32_t peerId, uint32_t streamId, uint64_t now,
                const frame::RTPFNEHeader& fneHeader, const frame::RTPHeader& rtpHeader, const uint8_t* buffer, int length);

            /**
             * @brief Handles NET_FUNC::INCALL_CTRL packets.
             * @param network Instance of the TrafficNetwork class.
             * @param peerId Peer ID.
             * @param streamId Stream ID.
             * @param now Current time in milliseconds.
             * @param fneHeader RTP FNE Header.
             * @param rtpHeader RTP Header.
             * @param buffer Buffer containing message to send to peer.
             * @param length Length of buffer.
             * @returns bool True, if the packet was handled, otherwise false.
             */
            static bool inCallControl(Network* network, uint32_t peerId, uint32_t streamId, uint64_t now,
                const frame::RTPFNEHeader& fneHeader, const frame::RTPHeader& rtpHeader, const uint8_t* buffer, int length);

            /**
             * @brief Handles NET_FUNC::NAK packets.
             * @param network Instance of the TrafficNetwork class.
             * @param peerId Peer ID.
             * @param streamId Stream ID.
             * @param now Current time in milliseconds.
             * @param fneHeader RTP FNE Header.
             * @param rtpHeader RTP Header.
             * @param buffer Buffer containing message to send to peer.
             * @param length Length of buffer.
             * @returns bool True, if the packet was handled, otherwise false.
             */
            static bool nak(Network* network, uint32_t peerId, uint32_t streamId, uint64_t now,
                const frame::RTPFNEHeader& fneHeader, const frame::RTPHeader& rtpHeader, const uint8_t* buffer, int length);
            /**
             * @brief Handles NET_FUNC::ACK packets.
             * @param network Instance of the TrafficNetwork class.
             * @param peerId Peer ID.
             * @param streamId Stream ID.
             * @param now Current time in milliseconds.
             * @param fneHeader RTP FNE Header.
             * @param rtpHeader RTP Header.
             * @param buffer Buffer containing message to send to peer.
             * @param length Length of buffer.
             * @returns bool True, if the packet was handled, otherwise false.
             */
            static bool ack(Network* network, uint32_t peerId, uint32_t streamId, uint64_t now,
                const frame::RTPFNEHeader& fneHeader, const frame::RTPHeader& rtpHeader, const uint8_t* buffer, int length);

            /**
             * @brief Handles NET_FUNC::KEY_RSP packets.
             * @param network Instance of the TrafficNetwork class.
             * @param peerId Peer ID.
             * @param streamId Stream ID.
             * @param now Current time in milliseconds.
             * @param fneHeader RTP FNE Header.
             * @param rtpHeader RTP Header.
             * @param buffer Buffer containing message to send to peer.
             * @param length Length of buffer.
             * @returns bool True, if the packet was handled, otherwise false.
             */
            static bool keyResponse(Network* network, uint32_t peerId, uint32_t streamId, uint64_t now,
                const frame::RTPFNEHeader& fneHeader, const frame::RTPHeader& rtpHeader, const uint8_t* buffer, int length);
            /**
             * @brief Handles NET_FUNC::KEY_KEK_RSP packets.
             * @param network Instance of the TrafficNetwork class.
             * @param peerId Peer ID.
             * @param streamId Stream ID.
             * @param now Current time in milliseconds.
             * @param fneHeader RTP FNE Header.
             * @param rtpHeader RTP Header.
             * @param buffer Buffer containing message to send to peer.
             * @param length Length of buffer.
             * @returns bool True, if the packet was handled, otherwise false.
             */
            static bool kekKeyResponse(Network* network, uint32_t peerId, uint32_t streamId, uint64_t now,
                const frame::RTPFNEHeader& fneHeader, const frame::RTPHeader& rtpHeader, const uint8_t* buffer, int length);

            /**
             * @brief Handles NET_FUNC::MST_DISC packets.
             * @param network Instance of the TrafficNetwork class.
             * @param peerId Peer ID.
             * @param streamId Stream ID.
             * @param now Current time in milliseconds.
             * @param fneHeader RTP FNE Header.
             * @param rtpHeader RTP Header.
             * @param buffer Buffer containing message to send to peer.
             * @param length Length of buffer.
             * @returns bool True, if the packet was handled, otherwise false.
             */
            static bool masterDisconnect(Network* network, uint32_t peerId, uint32_t streamId, uint64_t now,
                const frame::RTPFNEHeader& fneHeader, const frame::RTPHeader& rtpHeader, const uint8_t* buffer, int length);

            /**
             * @brief Handles NET_FUNC::PONG packets.
             * @param network Instance of the TrafficNetwork class.
             * @param peerId Peer ID.
             * @param streamId Stream ID.
             * @param now Current time in milliseconds.
             * @param fneHeader RTP FNE Header.
             * @param rtpHeader RTP Header.
             * @param buffer Buffer containing message to send to peer.
             * @param length Length of buffer.
             * @returns bool True, if the packet was handled, otherwise false.
             */
            static bool pong(Network* network, uint32_t peerId, uint32_t streamId, uint64_t now,
                const frame::RTPFNEHeader& fneHeader, const frame::RTPHeader& rtpHeader, const uint8_t* buffer, int length);
        };

        /**
         * @brief Helper to verify the given RTP sequence for the given RTP stream.
         * @param[out] lastRxSeq Last Received Sequence.
         * @return MULTIPLEX_RET_CODE Return code.
         */
        MULTIPLEX_RET_CODE verifyStream(uint16_t* lastRxSeq);

        /**
         * @brief Optionally consumes an accepted protocol frame with its transport metadata.
         * @param subFunction Protocol subfunction.
         * @param[in] data Frame payload, valid only during this call.
         * @param length Payload length in bytes.
         * @param streamId Stream ID carried by this frame.
         * @param ssrc Forwarded RTP source; may identify a masking FNE instead of the original peer.
         * @returns bool True if consumed, false to use the existing receive ring buffer.
         */
        virtual bool queueProtocolFrame(uint8_t subFunction, const uint8_t* data, uint32_t length,
            uint32_t streamId, uint32_t ssrc);

        /**
         * @brief User overrideable handler that allows user code to process network packets not handled by this class.
         * @param peerId Peer ID.
         * @param opcode FNE network opcode pair.
         * @param[in] data Buffer containing message to send to peer.
         * @param length Length of buffer.
         * @param streamId Stream ID.
         * @param fneHeader RTP FNE Header.
         * @param rtpHeader RTP Header.
         */
        virtual void userPacketHandler(uint32_t peerId, FrameQueue::OpcodePair opcode, const uint8_t* data = nullptr, uint32_t length = 0U,
            uint32_t streamId = 0U, const frame::RTPFNEHeader& fneHeader = frame::RTPFNEHeader(), const frame::RTPHeader& rtpHeader = frame::RTPHeader());
        /**
         * @brief User overrideable handler that allows user code to process NAKs received from the master.
         * @param peerId Peer ID.
         * @param reason Reason code.
         * @param fneHeader RTP FNE Header.
         * @param rtpHeader RTP Header.
         */
        virtual bool userNakHandler(uint32_t peerId, uint16_t reason, const frame::RTPFNEHeader& fneHeader = frame::RTPFNEHeader(), const frame::RTPHeader& rtpHeader = frame::RTPHeader());

        /**
         * @brief Writes login request to the network.
         * \code{.unparsed}
         *  Below is the representation of the data layout for the repeater/end point login message.
         *  The message is 8 bytes in length.
         * 
         *  Byte 0               1               2               3
         *  Bit  7 6 5 4 3 2 1 0 7 6 5 4 3 2 1 0 7 6 5 4 3 2 1 0 7 6 5 4 3 2 1 0
         *      +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
         *      | Protocol Tag (RPTL)                                           |
         *      +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
         *      | Peer ID                                                       |
         *      +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
         * \endcode
         * @returns bool True, if login request was sent, otherwise false.
         */
        bool writeLogin();
        /**
         * @brief Writes network authentication challenge.
         * \code{.unparsed}
         *  Below is the representation of the data layout for the repeater/end point login message.
         *  The message is 40 bytes in length.
         * 
         *  Byte 0               1               2               3
         *  Bit  7 6 5 4 3 2 1 0 7 6 5 4 3 2 1 0 7 6 5 4 3 2 1 0 7 6 5 4 3 2 1 0
         *      +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
         *      | Protocol Tag (RPTK)                                           |
         *      +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
         *      | Peer ID                                                       |
         *      +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
         *      | 30 bytes of SHA-256 ......................................... |
         *      +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
         * \endcode
         * @returns bool True, if authorization response was sent, otherwise false.
         */
        bool writeAuthorisation();
        /**
         * @brief Writes modem configuration to the network.
         * \code{.unparsed}
         *  Below is the representation of the data layout for the repeater/end point login message.
         *  The message is 40 bytes in length.
         * 
         *  Byte 0               1               2               3
         *  Bit  7 6 5 4 3 2 1 0 7 6 5 4 3 2 1 0 7 6 5 4 3 2 1 0 7 6 5 4 3 2 1 0
         *      +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
         *      | Protocol Tag (RPTC)                                           |
         *      +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
         *      | Reserved                                                      |
         *      +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
         *      | Variable Length JSON Payload ................................ |
         *      +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
         * 
         * The JSON payload is variable length and looks like this:
         *  {
         *      "identity": "<Peer Identity String>",
         *      "rxFrequency": <Peer Rx Frequency in Hz>,
         *      "txFrequency": <Peer Tx Frequency in Hz>,
         *      "info":
         *      {
         *          "latitude": <Peer Geographical Latitude>,
         *          "longitude": <Peer Geographical Longitude>,
         *          "height": <Peer Height (in meters)>,
         *          "location": "<Textual String Describing Peer Location>"
         *      },
         *      "channel":
         *      {
         *          "txPower": <Peer Transmit Power (in W)>,
         *          "txOffsetMhz": <Peer Transmit Offset (in MHz)>,
         *          "chBandwidthKhz": <Peer Channel Bandwidth (in KHz>,
         *          "channelId": <Channel ID from the IDEN channel bandplan>,
         *          "channelNo": <Channel Number from the IDEN channel bandplan>,
         *      },
         *      "software": "<Textual hardcoded string containing software watermark>",
         *  }
         * 
         * These are extra parameters used in the root of the above JSON.
         *  {
         *      "externalPeer": <Boolean flag indicating whether or not this peer is a linked CFNE peer>,
         *      "masterPeerId": <Linked CFNE peer's FNE master peer ID>,
         * 
         *      "conventionalPeer": <Boolean flag indicating whether or not this is a conventional peer>,
         * 
         *      "sysView": <Boolean flag indicating whether or not this peer is a SysView peer>,
         *  }
         * \endcode
         * @returns bool True, if configuration response was sent, otherwise false.
         */
        virtual bool writeConfig();
        /**
         * @brief Writes a network stay-alive ping.
         * \code{.unparsed}
         *  Below is the representation of the data layout for the repeater/end point login message.
         *  The message is 1 bytes in length.
         * 
         *  Byte 0
         *  Bit  7 6 5 4 3 2 1 0
         *      +-+-+-+-+-+-+-+-+
         *      | Reserved      |
         *      +-+-+-+-+-+-+-+-+
         * \endcode
         * @returns bool True, if stay-alive ping was sent, otherwise false.
         */
        bool writePing();

    private:
        /**
         * @brief Clear transaction state before notifying its owner of completion or failure.
         * @param bundle Authenticated response on success; unused for errors.
         * @param error Empty for a valid response, or a local failure reason without payload contents.
         */
        void completeProvisioning(const provisioning::Bundle& bundle, const std::string& error);
    };
} // namespace network

#endif // __NETWORK_H__

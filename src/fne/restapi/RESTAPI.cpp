// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Converged FNE Software
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2024-2026 Bryan Biedenkapp, N2PLL
 *  Copyright (C) 2024 P. McDonnell, W3AXL
 *
 */
#include "fne/Defines.h"
#include "common/edac/SHA256.h"
#include "common/json/json.h"
#include "common/lookups/AffiliationLookup.h"
#include "common/Log.h"
#include "common/Utils.h"
#include "fne/network/callhandler/TagDMRData.h"
#include "fne/network/callhandler/TagP25Data.h"
#include "fne/network/SpanningTree.h"
#include "fne/restapi/RESTAPI.h"
#include "HostFNE.h"

using namespace network;
using namespace restapi;
using namespace restapi::http;
using namespace lookups;
using namespace fne_restapi;

#include <cstdio>
#include <cstdlib>
#include <cassert>
#include <cstring>

#include <memory>
#include <cmath>
#include <stdexcept>
#include <unordered_map>

// ---------------------------------------------------------------------------
//  Macros
// ---------------------------------------------------------------------------

#define REST_API_BIND(funcAddr, classInstance) std::bind(&funcAddr, classInstance, std::placeholders::_1,  std::placeholders::_2, std::placeholders::_3)

// ---------------------------------------------------------------------------
//  Constants
// ---------------------------------------------------------------------------

#define HEALTH_INIT                                     "INITIALIZING"
#define HEALTH_IDLE                                     "IDLE"
#define HEALTH_DEGRADED                                 "DEGRADED"
#define HEALTH_FAILED                                   "FAILED"
#define HEALTH_PARTITIONED                              "PARTITIONED"
#define HEALTH_HEALTHY                                  "HEALTHY"
#define HEALTH_UNAVAILABLE                              "UNAVAILABLE"

#define HEALTH_REASON_ALL_UPSTREAMS_DISCONNECTED        "ALL_UPSTREAMS_DISCONNECTED"
#define HEALTH_REASON_TRAFFIC_DATA_PLANE_STALLED        "TRAFFIC_DATA_PLANE_STALLED"
#define HEALTH_REASON_METADATA_NETWORK_UNAVAILABLE      "METADATA_NETWORK_UNAVAILABLE"
#define HEALTH_REASON_METADATA_DATA_PLANE_STALLED       "METADATA_DATA_PLANE_STALLED"
#define HEALTH_REASON_TRAFFIC_INBOUND_QUEUE_STALLED     "TRAFFIC_INBOUND_QUEUE_STALLED"
#define HEALTH_REASON_METADATA_INBOUND_QUEUE_STALLED    "METADATA_INBOUND_QUEUE_STALLED"
#define HEALTH_REASON_UPSTREAM_CONNECTIVITY_DEGRADED    "UPSTREAM_CONNECTIVITY_DEGRADED"
#define HEALTH_REASON_METADATA_UPDATES_MISSED           "METADATA_UPDATES_MISSED"
#define HEALTH_REASON_TRAFFIC_NETWORK_UNAVAILABLE       "TRAFFIC_NETWORK_UNAVAILABLE"
#define HEALTH_REASON_NO_RIDS_DEFINED                   "NO_RIDS_DEFINED"
#define HEALTH_REASON_NO_TGIDS_DEFINES                  "NO_TGIDS_DEFINED"
#define HEALTH_REASON_NO_PEERS_DEFINED                  "NO_PEERS_DEFINED"

// ---------------------------------------------------------------------------
//  Global Functions
// ---------------------------------------------------------------------------
namespace fne_restapi {

/**
 * @brief Helper to format string.
 * 
 * @tparam FormatArgs 
 * @param format String format.
 * @param args 
 * @returns std::string Output string.
 */
template<typename ... FormatArgs>
std::string string_format(const std::string& format, FormatArgs ... args)
{
    int size_s = std::snprintf(nullptr, 0, format.c_str(), args ...) + 1; // extra space for '\0'
    if (size_s <= 0)
        throw std::runtime_error("Error during string formatting.");

    auto size = static_cast<size_t>(size_s);
    std::unique_ptr<char[]> buf(new char[ size ]);
    std::snprintf(buf.get(), size, format.c_str(), args ...);

    return std::string(buf.get(), buf.get() + size - 1);
}

/**
 * @brief Helper to set the default response status.
 * @param obj JSON object to fill with default status.
 */
void setResponseDefaultStatus(json::object& obj)
{
    int s = (int)HTTPPayload::OK;
    obj["status"].set<int>(s);
}

/**
 * @brief Helper to generate a error payload.
 * @param reply HTTP reply.
 * @param message Textual error message to send.
 * @param status HTTP status to send.
 */
void errorPayload(HTTPPayload& reply, std::string message, HTTPPayload::StatusType status = HTTPPayload::BAD_REQUEST)
{
    HTTPPayload rep;
    rep.status = status;

    json::object response = json::object();

    int s = (int)rep.status;
    response["status"].set<int>(s);
    response["message"].set<std::string>(message);

    reply.payload(response);
}

/**
 * @brief Helper to parse the request body as a JSON object.
 * @param request HTTP request.
 * @param reply HTTP reply.
 * @param obj JSON object to fille with parsed request body.
 * @returns bool True, if request body was parsed, otherwise false.
 */
bool parseRequestBody(const HTTPPayload& request, HTTPPayload& reply, json::object& obj)
{
    std::string contentType = request.headers.find("Content-Type");
    if (contentType != "application/json") {
        reply = HTTPPayload::statusPayload(HTTPPayload::BAD_REQUEST, "application/json");
        return false;
    }

    // parse JSON body
    json::value v;
    std::string err = json::parse(v, request.content);
    if (!err.empty()) {
        errorPayload(reply, err);
        return false;
    }

    // ensure parsed JSON is an object
    if (!v.is<json::object>()) {
        errorPayload(reply, "Request was not a valid JSON object.");
        return false;
    }

    obj = v.get<json::object>();
    return true;
}

/**
 * @brief Helper to convert a TalkgroupRuleGroupVoice to JSON.
 * @param groupVoice Instance of TalkgroupRuleGroupVoice to convert to JSON.
 * @returns json::object JSON object.
 */
json::object tgToJson(const TalkgroupRuleGroupVoice& groupVoice) 
{
    json::object tg = json::object();

    std::string tgName = groupVoice.name();
    tg["name"].set<std::string>(tgName);
    std::string tgAlias = groupVoice.nameAlias();
    tg["alias"].set<std::string>(tgAlias);
    bool invalid = groupVoice.isInvalid();
    tg["invalid"].set<bool>(invalid);

    // source stanza
    {
        json::object source = json::object();
        uint32_t tgId = groupVoice.source().tgId();
        source["tgid"].set<uint32_t>(tgId);
        uint8_t tgSlot = groupVoice.source().tgSlot();
        source["slot"].set<uint8_t>(tgSlot);
        tg["source"].set<json::object>(source);
    }

    // config stanza
    {
        json::object config = json::object();
        bool active = groupVoice.config().active();
        config["active"].set<bool>(active);
        bool affiliated = groupVoice.config().affiliated();
        config["affiliated"].set<bool>(affiliated);
        bool parrot = groupVoice.config().parrot();
        config["parrot"].set<bool>(parrot);
        uint8_t strapping = groupVoice.config().strapping();
        config["strapping"].set<uint8_t>(strapping);

        json::array inclusions = json::array();
        std::vector<uint32_t> inclusion = groupVoice.config().inclusion();
        if (inclusion.size() > 0) {
            for (auto inclEntry : inclusion) {
                uint32_t peerId = inclEntry;
                inclusions.push_back(json::value((double)peerId));
            }
        }
        config["inclusion"].set<json::array>(inclusions);

        json::array exclusions = json::array();
        std::vector<uint32_t> exclusion = groupVoice.config().exclusion();
        if (exclusion.size() > 0) {
            for (auto exclEntry : exclusion) {
                uint32_t peerId = exclEntry;
                exclusions.push_back(json::value((double)peerId));
            }
        }
        config["exclusion"].set<json::array>(exclusions);

        json::array rewrites = json::array();
        std::vector<lookups::TalkgroupRuleRewrite> rewrite = groupVoice.config().rewrite();
        if (rewrite.size() > 0) {
            for (auto rewrEntry : rewrite) {
                json::object rewrite = json::object();
                uint32_t peerId = rewrEntry.peerId();
                rewrite["peerid"].set<uint32_t>(peerId);
                uint32_t tgId = rewrEntry.tgId();
                rewrite["tgid"].set<uint32_t>(tgId);
                uint8_t tgSlot = rewrEntry.tgSlot();
                rewrite["slot"].set<uint8_t>(tgSlot);

                rewrites.push_back(json::value(rewrite));
            }
        }
        config["rewrite"].set<json::array>(rewrites);

        json::array always = json::array();
        std::vector<uint32_t> alwaysSend = groupVoice.config().alwaysSend();
        if (alwaysSend.size() > 0) {
            for (auto alwaysEntry : alwaysSend) {
                uint32_t peerId = alwaysEntry;
                always.push_back(json::value((double)peerId));
            }
        }
        config["always"].set<json::array>(always);

        json::array preferreds = json::array();
        std::vector<uint32_t> preferred = groupVoice.config().preferred();
        if (preferred.size() > 0) {
            for (auto prefEntry : preferred) {
                uint32_t peerId = prefEntry;
                preferreds.push_back(json::value((double)peerId));
            }
        }
        config["preferred"].set<json::array>(preferreds);

        json::array permittedRIDs = json::array();
        std::vector<uint32_t> permittedRID = groupVoice.config().permittedRIDs();
        if (permittedRID.size() > 0) {
            for (auto entry : permittedRID) {
                uint32_t rid = entry;
                permittedRIDs.push_back(json::value((double)rid));
            }
        }
        config["permittedRids"].set<json::array>(permittedRIDs);

        tg["config"].set<json::object>(config);
    }

    return tg;
}

/**
 * @brief Helper to convert JSON to a TalkgroupRuleGroupVoice.
 * @param req JSON request.
 * @param reply HTTP reply.
 * @returns TalkgroupRuleGroupVoice TalkgroupRuleGroupVoice object.
 */
TalkgroupRuleGroupVoice jsonToTG(json::object& req, HTTPPayload& reply) 
{
    TalkgroupRuleGroupVoice groupVoice = TalkgroupRuleGroupVoice();

    // validate parameters
    if (!req["name"].is<std::string>()) {
        errorPayload(reply, "TG \"name\" was not a valid string");
        LogDebug(LOG_REST, "TG \"name\" was not a valid string");
        return TalkgroupRuleGroupVoice();
    }

    groupVoice.name(req["name"].get<std::string>());

    if (!req["alias"].is<std::string>()) {
        errorPayload(reply, "TG \"alias\" was not a valid string");
        LogDebug(LOG_REST, "TG \"alias\" was not a valid string");
        return TalkgroupRuleGroupVoice();
    }

    groupVoice.nameAlias(req["alias"].get<std::string>());

    // source stanza
    {
        if (!req["source"].is<json::object>()) {
            errorPayload(reply, "TG \"source\" was not a valid JSON object");
            LogDebug(LOG_REST,  "TG \"source\" was not a valid JSON object");
            return TalkgroupRuleGroupVoice();
        }
        json::object sourceObj = req["source"].get<json::object>();

        if (!sourceObj["tgid"].is<uint32_t>()) {
            errorPayload(reply, "TG source \"tgid\" was not a valid number");
            LogDebug(LOG_REST,  "TG source \"tgid\" was not a valid number");
            return TalkgroupRuleGroupVoice();
        }

        if (!sourceObj["slot"].is<uint8_t>()) {
            errorPayload(reply, "TG source \"slot\" was not a valid number");
            LogDebug(LOG_REST,  "TG source \"slot\" was not a valid number");
            return TalkgroupRuleGroupVoice();
        }

        TalkgroupRuleGroupVoiceSource source = groupVoice.source();
        source.tgId(sourceObj["tgid"].get<uint32_t>());
        source.tgSlot(sourceObj["slot"].get<uint8_t>());

        groupVoice.source(source);
    }

    // config stanza
    {
        if (!req["config"].is<json::object>()) {
            errorPayload(reply, "TG \"config\" was not a valid JSON object");
            LogDebug(LOG_REST,  "TG \"config\" was not a valid JSON object");
            return TalkgroupRuleGroupVoice();
        }
        json::object configObj = req["config"].get<json::object>();

        if (!configObj["active"].is<bool>()) {
            errorPayload(reply, "TG configuration \"active\" was not a valid boolean");
            LogDebug(LOG_REST,  "TG configuration \"active\" was not a valid boolean");
            return TalkgroupRuleGroupVoice();
        }

        if (!configObj["affiliated"].is<bool>()) {
            errorPayload(reply, "TG configuration \"affiliated\" was not a valid boolean");
            LogDebug(LOG_REST,  "TG configuration \"affiliated\" was not a valid boolean");
            return TalkgroupRuleGroupVoice();
        }

        if (!configObj["parrot"].is<bool>()) {
            errorPayload(reply, "TG configuration \"parrot\" slot was not a valid boolean");
            LogDebug(LOG_REST,  "TG configuration \"parrot\" slot was not a valid boolean");
            return TalkgroupRuleGroupVoice();
        }

        uint8_t strapping = TG_STRAPPING_SELECTABLE;
        if (configObj["strapping"].is<uint8_t>()) {
            strapping = configObj["strapping"].get<uint8_t>();
        }

        TalkgroupRuleConfig config = groupVoice.config();
        config.active(configObj["active"].get<bool>());
        config.affiliated(configObj["affiliated"].get<bool>());
        config.parrot(configObj["parrot"].get<bool>());
        config.strapping(strapping);

        if (!configObj["inclusion"].is<json::array>()) {
            errorPayload(reply, "TG configuration \"inclusion\" was not a valid JSON array");
            LogDebug(LOG_REST,  "TG configuration \"inclusion\" was not a valid JSON array");
            return TalkgroupRuleGroupVoice();
        }
        json::array inclusions = configObj["inclusion"].get<json::array>();

        std::vector<uint32_t> inclusion = groupVoice.config().inclusion();
        if (inclusions.size() > 0) {
            for (auto inclEntry : inclusions) {
                if (!inclEntry.is<uint32_t>()) {
                    errorPayload(reply, "TG configuration inclusion value was not a valid number");
                    LogDebug(LOG_REST,  "TG configuration inclusion value was not a valid number (was %s)", inclEntry.to_type().c_str());
                    return TalkgroupRuleGroupVoice();
                }

                inclusion.push_back(inclEntry.get<uint32_t>());
            }
            config.inclusion(inclusion);
        }

        if (!configObj["exclusion"].is<json::array>()) {
            errorPayload(reply, "TG configuration \"exclusion\" was not a valid JSON array");
            LogDebug(LOG_REST,  "TG configuration \"exclusion\" was not a valid JSON array");
            return TalkgroupRuleGroupVoice();
        }
        json::array exclusions = configObj["exclusion"].get<json::array>();

        std::vector<uint32_t> exclusion = groupVoice.config().exclusion();
        if (exclusions.size() > 0) {
            for (auto exclEntry : exclusions) {
                if (!exclEntry.is<uint32_t>()) {
                    errorPayload(reply, "TG configuration exclusion value was not a valid number");
                    LogDebug(LOG_REST,  "TG configuration exclusion value was not a valid number");
                    return TalkgroupRuleGroupVoice();
                }

                exclusion.push_back(exclEntry.get<uint32_t>());
            }
            config.exclusion(exclusion);
        }

        if (!configObj["rewrite"].is<json::array>()) {
            errorPayload(reply, "TG configuration \"rewrite\" was not a valid JSON array");
            LogDebug(LOG_REST,  "TG configuration \"rewrite\" was not a valid JSON array");
            return TalkgroupRuleGroupVoice();
        }
        json::array rewrites = configObj["rewrite"].get<json::array>();

        std::vector<lookups::TalkgroupRuleRewrite> rewrite = groupVoice.config().rewrite();
        if (rewrites.size() > 0) {
            for (auto rewrEntry : rewrites) {
                if (!rewrEntry.is<json::object>()) {
                    errorPayload(reply, "TG rewrite value was not a valid JSON object");
                    LogDebug(LOG_REST,  "TG rewrite value was not a valid JSON object");
                    return TalkgroupRuleGroupVoice();
                }
                json::object rewriteObj = rewrEntry.get<json::object>();

                TalkgroupRuleRewrite rewriteRule = TalkgroupRuleRewrite();

                if (!rewriteObj["peerid"].is<uint32_t>()) {
                    errorPayload(reply, "TG rewrite rule \"peerid\" was not a valid number");
                    LogDebug(LOG_REST,  "TG rewrite rule \"peerid\" was not a valid number");
                    return TalkgroupRuleGroupVoice();
                }

                if (!rewriteObj["tgid"].is<uint32_t>()) {
                    errorPayload(reply, "TG rewrite rule \"tgid\" was not a valid number");
                    LogDebug(LOG_REST,  "TG rewrite rule \"tgid\" was not a valid number");
                    return TalkgroupRuleGroupVoice();
                }

                if (!rewriteObj["slot"].is<uint8_t>()) {
                    errorPayload(reply, "TG rewrite rule \"slot\" was not a valid number");
                    LogDebug(LOG_REST,  "TG rewrite rule \"slot\" was not a valid number");
                    return TalkgroupRuleGroupVoice();
                }

                rewriteRule.peerId(rewriteObj["peerid"].get<uint32_t>());
                rewriteRule.tgId(rewriteObj["tgid"].get<uint32_t>());
                rewriteRule.tgSlot(rewriteObj["slot"].get<uint8_t>());

                rewrite.push_back(rewriteRule);
            }
            config.rewrite(rewrite);
        }

        if (!configObj["always"].is<json::array>()) {
            errorPayload(reply, "TG configuration \"always\" was not a valid JSON array");
            LogDebug(LOG_REST,  "TG configuration \"always\" was not a valid JSON array");
            return TalkgroupRuleGroupVoice();
        }
        json::array always = configObj["always"].get<json::array>();

        std::vector<uint32_t> alwaysSend = groupVoice.config().alwaysSend();
        if (always.size() > 0) {
            for (auto alwaysEntry : always) {
                if (!alwaysEntry.is<uint32_t>()) {
                    errorPayload(reply, "TG configuration always value was not a valid number");
                    LogDebug(LOG_REST,  "TG configuration always value was not a valid number");
                    return TalkgroupRuleGroupVoice();
                }

                alwaysSend.push_back(alwaysEntry.get<uint32_t>());
            }
            config.alwaysSend(alwaysSend);
        }

        if (!configObj["preferred"].is<json::array>()) {
            errorPayload(reply, "TG configuration \"preferred\" was not a valid JSON array");
            LogDebug(LOG_REST,  "TG configuration \"preferred\" was not a valid JSON array");
            return TalkgroupRuleGroupVoice();
        }
        json::array preferreds = configObj["preferred"].get<json::array>();

        std::vector<uint32_t> preferred = groupVoice.config().preferred();
        if (preferreds.size() > 0) {
            for (auto prefEntry : preferreds) {
                if (!prefEntry.is<uint32_t>()) {
                    errorPayload(reply, "TG configuration preferred value was not a valid number");
                    LogDebug(LOG_REST,  "TG configuration preferred value was not a valid number");
                    return TalkgroupRuleGroupVoice();
                }

                preferred.push_back(prefEntry.get<uint32_t>());
            }
            config.preferred(preferred);
        }

        if (!configObj["permittedRids"].is<json::array>()) {
            errorPayload(reply, "TG configuration \"permittedRids\" was not a valid JSON array");
            LogDebug(LOG_REST,  "TG configuration \"permittedRids\" was not a valid JSON array");
            return TalkgroupRuleGroupVoice();
        }
        json::array permittedRIDs = configObj["permittedRids"].get<json::array>();

        std::vector<uint32_t> permittedRID = groupVoice.config().permittedRIDs();
        if (permittedRIDs.size() > 0) {
            for (auto entry : permittedRIDs) {
                if (!entry.is<uint32_t>()) {
                    errorPayload(reply, "TG configuration permitted RID value was not a valid number");
                    LogDebug(LOG_REST,  "TG configuration permitted RID value was not a valid number");
                    return TalkgroupRuleGroupVoice();
                }

                permittedRID.push_back(entry.get<uint32_t>());
            }
            config.permittedRIDs(permittedRID);
        }

        groupVoice.config(config);
    }

    return groupVoice;
}

} // namespace fne_restapi

// ---------------------------------------------------------------------------
//  Public Class Members
// ---------------------------------------------------------------------------

/* Initializes a new instance of the RESTAPI class. */

RESTAPI::RESTAPI(const std::string& address, uint16_t port, const std::string& password,
    const std::string& keyFile, const std::string& certFile, bool enableSSL, HostFNE* host, bool debug) :
    m_dispatcher(debug),
    m_restServer(address, port, debug),
#if defined(ENABLE_SSL)
    m_restSecureServer(address, port, debug),
    m_enableSSL(enableSSL),
#endif // ENABLE_SSL
    m_random(),
    m_password(password),
    m_passwordHash(nullptr),
    m_debug(debug),
    m_host(host),
    m_network(nullptr),
    m_ridLookup(nullptr),
    m_ridAliasLookup(nullptr),
    m_tidLookup(nullptr),
    m_peerListLookup(nullptr),
    m_adjSiteMapLookup(nullptr),
    m_cryptoLookup(nullptr),
    m_authTokens()
{
    assert(!address.empty());
    assert(port > 0U);
    assert(!password.empty());

    size_t size = password.size();

    uint8_t* in = new uint8_t[size];
    for (size_t i = 0U; i < size; i++)
        in[i] = password.at(i);

    m_passwordHash = new uint8_t[32U];
    ::memset(m_passwordHash, 0x00U, 32U);

    edac::SHA256 sha256;
    sha256.buffer(in, (uint32_t)(size), m_passwordHash);

    delete[] in;

    if (m_debug) {
        Utils::dump("RESTAPI::RESTAPI(), REST Password Hash", m_passwordHash, 32U);
    }

#if defined(ENABLE_SSL)
    if (m_enableSSL) {
        if (!m_restSecureServer.setCertAndKey(keyFile, certFile)) {
            m_enableSSL = false;
            ::LogError(LOG_REST, "failed to initialize SSL for HTTPS, disabling SSL");
        }
    }
#endif // ENABLE_SSL

    std::random_device rd;
    std::mt19937 mt(rd());
    m_random = mt;
}

/* Finalizes a instance of the RESTAPI class. */

RESTAPI::~RESTAPI()
{
    if (m_passwordHash != nullptr) {
        delete[] m_passwordHash;
    }
}

/* Sets the instances of the Radio ID and Talkgroup ID lookup tables. */

void RESTAPI::setLookups(lookups::RadioIdLookup* ridLookup, lookups::RadioAliasLookup* ridAliasLookup, lookups::TalkgroupRulesLookup* tidLookup, 
    ::lookups::PeerListLookup* peerListLookup, ::lookups::AdjSiteMapLookup* adjMapLookup,
    CryptoContainer* cryptoLookup)
{
    m_ridLookup = ridLookup;
    m_ridAliasLookup = ridAliasLookup;
    m_tidLookup = tidLookup;
    m_peerListLookup = peerListLookup;
    m_adjSiteMapLookup = adjMapLookup;
    m_cryptoLookup = cryptoLookup;
}

/* Sets the instance of the traffic network. */

void RESTAPI::setNetwork(network::TrafficNetwork* network)
{
    m_network = network;
}

/* Opens connection to the network. */

bool RESTAPI::open()
{
    initializeEndpoints();
#if defined(ENABLE_SSL)
    if (m_enableSSL) {
        m_restSecureServer.open();
        m_restSecureServer.setHandler(m_dispatcher);
    } else {
#endif // ENABLE_SSL
        m_restServer.open();
        m_restServer.setHandler(m_dispatcher);
#if defined(ENABLE_SSL)
    }
#endif // ENABLE_SSL

    return run();
}

/* Closes connection to the network. */

void RESTAPI::close()
{
#if defined(ENABLE_SSL)
    if (m_enableSSL) {
        m_restSecureServer.stop();
    } else {
#endif // ENABLE_SSL
        m_restServer.stop();
#if defined(ENABLE_SSL)
    }
#endif // ENABLE_SSL
    wait();
}

// ---------------------------------------------------------------------------
//  Private Class Members
// ---------------------------------------------------------------------------

/* Thread entry point. This function is provided to run the thread for the REST API services. */

void RESTAPI::entry()
{
#if defined(ENABLE_SSL)
    if (m_enableSSL) {
        m_restSecureServer.run();
    } else {
#endif // ENABLE_SSL
        m_restServer.run();
#if defined(ENABLE_SSL)
    }
#endif // ENABLE_SSL
}

/* Helper to initialize REST API endpoints. */

void RESTAPI::initializeEndpoints()
{
    m_dispatcher.match(PUT_AUTHENTICATE).put(REST_API_BIND(RESTAPI::restAPI_PutAuth, this));

    m_dispatcher.match(GET_VERSION).get(REST_API_BIND(RESTAPI::restAPI_GetVersion, this));
    m_dispatcher.match(GET_STATUS).get(REST_API_BIND(RESTAPI::restAPI_GetStatus, this));

    m_dispatcher.match(FNE_GET_PEER_QUERY).get(REST_API_BIND(RESTAPI::restAPI_GetPeerQuery, this));
    m_dispatcher.match(FNE_GET_PEER_COUNT).get(REST_API_BIND(RESTAPI::restAPI_GetPeerCount, this));
    m_dispatcher.match(FNE_PEER_DIAGNOSTICS)
        .get(REST_API_BIND(RESTAPI::restAPI_GetPeerDiagnostics, this))
        .put(REST_API_BIND(RESTAPI::restAPI_PutPeerDiagnostics, this));
    m_dispatcher.match(FNE_PUT_PEER_RESET).put(REST_API_BIND(RESTAPI::restAPI_PutPeerReset, this));
    m_dispatcher.match(FNE_PUT_PEER_RESET_CONN).put(REST_API_BIND(RESTAPI::restAPI_PutPeerResetConn, this));

    m_dispatcher.match(FNE_GET_PEER_LIST).get(REST_API_BIND(RESTAPI::restAPI_GetPeerList, this));
    m_dispatcher.match(FNE_PUT_PEER_ADD).put(REST_API_BIND(RESTAPI::restAPI_PutPeerAdd, this));
    m_dispatcher.match(FNE_PUT_PEER_DELETE).put(REST_API_BIND(RESTAPI::restAPI_PutPeerDelete, this));
    m_dispatcher.match(FNE_GET_PEER_COMMIT).get(REST_API_BIND(RESTAPI::restAPI_GetPeerCommit, this));
    m_dispatcher.match(FNE_PUT_PEER_NAK_PEERID).put(REST_API_BIND(RESTAPI::restAPI_PutPeerNAKByPeerId, this));
    m_dispatcher.match(FNE_PUT_PEER_NAK_ADDRESS).put(REST_API_BIND(RESTAPI::restAPI_PutPeerNAKByAddress, this));

    m_dispatcher.match(FNE_GET_RID_QUERY).get(REST_API_BIND(RESTAPI::restAPI_GetRIDQuery, this));
    m_dispatcher.match(FNE_PUT_RID_ADD).put(REST_API_BIND(RESTAPI::restAPI_PutRIDAdd, this));
    m_dispatcher.match(FNE_PUT_RID_DELETE).put(REST_API_BIND(RESTAPI::restAPI_PutRIDDelete, this));
    m_dispatcher.match(FNE_GET_RID_COMMIT).get(REST_API_BIND(RESTAPI::restAPI_GetRIDCommit, this));
    m_dispatcher.match(FNE_GET_RID_ALIAS_QUERY).get(REST_API_BIND(RESTAPI::restAPI_GetRAQuery, this));
    m_dispatcher.match(FNE_PUT_RID_ALIAS_ADD).put(REST_API_BIND(RESTAPI::restAPI_PutRAAdd, this));
    m_dispatcher.match(FNE_PUT_RID_ALIAS_DELETE).put(REST_API_BIND(RESTAPI::restAPI_PutRADelete, this));
    m_dispatcher.match(FNE_GET_RID_ALIAS_COMMIT).get(REST_API_BIND(RESTAPI::restAPI_GetRACommit, this));

    m_dispatcher.match(FNE_GET_TGID_QUERY).get(REST_API_BIND(RESTAPI::restAPI_GetTGQuery, this));
    m_dispatcher.match(FNE_PUT_TGID_ADD).put(REST_API_BIND(RESTAPI::restAPI_PutTGAdd, this));
    m_dispatcher.match(FNE_PUT_TGID_DELETE).put(REST_API_BIND(RESTAPI::restAPI_PutTGDelete, this));
    m_dispatcher.match(FNE_GET_TGID_COMMIT).get(REST_API_BIND(RESTAPI::restAPI_GetTGCommit, this));

    m_dispatcher.match(FNE_GET_ADJ_MAP_LIST).get(REST_API_BIND(RESTAPI::restAPI_GetAdjMapList, this));
    m_dispatcher.match(FNE_PUT_ADJ_MAP_ADD).put(REST_API_BIND(RESTAPI::restAPI_PutAdjMapAdd, this));
    m_dispatcher.match(FNE_PUT_ADJ_MAP_DELETE).put(REST_API_BIND(RESTAPI::restAPI_PutAdjMapDelete, this));
    m_dispatcher.match(FNE_GET_ADJ_MAP_COMMIT).get(REST_API_BIND(RESTAPI::restAPI_GetAdjMapCommit, this));

    m_dispatcher.match(FNE_GET_CRYPTO_KEYS_LIST).get(REST_API_BIND(RESTAPI::restAPI_GetCryptoKeyList, this));

    m_dispatcher.match(FNE_GET_FORCE_UPDATE).get(REST_API_BIND(RESTAPI::restAPI_GetForceUpdate, this));

    m_dispatcher.match(FNE_GET_RELOAD_TGS).get(REST_API_BIND(RESTAPI::restAPI_GetReloadTGs, this));
    m_dispatcher.match(FNE_GET_RELOAD_RIDS).get(REST_API_BIND(RESTAPI::restAPI_GetReloadRIDs, this));
    m_dispatcher.match(FNE_GET_RELOAD_PEERLIST).get(REST_API_BIND(RESTAPI::restAPI_GetReloadPeerList, this));
    m_dispatcher.match(FNE_GET_RELOAD_CRYPTO).get(REST_API_BIND(RESTAPI::restAPI_GetReloadCrypto, this));

    m_dispatcher.match(FNE_GET_STATS).get(REST_API_BIND(RESTAPI::restAPI_GetStats, this));
    m_dispatcher.match(FNE_GET_HEALTH).get(REST_API_BIND(RESTAPI::restAPI_GetHealth, this));
    m_dispatcher.match(FNE_GET_RESET_TOTAL_CALLS).get(REST_API_BIND(RESTAPI::restAPI_GetResetTotalCalls, this));
    m_dispatcher.match(FNE_GET_RESET_ACTIVE_CALLS).get(REST_API_BIND(RESTAPI::restAPI_GetResetActiveCalls, this));
    m_dispatcher.match(FNE_GET_RESET_CALL_COLLISIONS).get(REST_API_BIND(RESTAPI::restAPI_GetResetCallCollisions, this));
    m_dispatcher.match(FNE_GET_RESET_CALL_SWITCHES).get(REST_API_BIND(RESTAPI::restAPI_GetResetCallSwitches, this));
    m_dispatcher.match(FNE_GET_UNIT_REG_LIST).get(REST_API_BIND(RESTAPI::restAPI_GetUnitRegList, this));
    m_dispatcher.match(FNE_GET_AFF_LIST).get(REST_API_BIND(RESTAPI::restAPI_GetAffList, this));
    m_dispatcher.match(FNE_GET_GRANT_LIST).get(REST_API_BIND(RESTAPI::restAPI_GetGrantList, this));

    m_dispatcher.match(FNE_GET_SPANNING_TREE).get(REST_API_BIND(RESTAPI::restAPI_GetSpanningTree, this));
    m_dispatcher.match(FNE_GET_RID_OPERATION_HISTORY, true).get(REST_API_BIND(RESTAPI::restAPI_GetRIDOperationHistory, this));
    m_dispatcher.match(FNE_GET_RID_OPERATION, true).get(REST_API_BIND(RESTAPI::restAPI_GetRIDOperation, this));

    /*
    ** Digital Mobile Radio
    */

    m_dispatcher.match(PUT_DMR_RID).put(REST_API_BIND(RESTAPI::restAPI_PutDMRRID, this));

    /*
    ** Project 25
    */

    m_dispatcher.match(PUT_P25_RID).put(REST_API_BIND(RESTAPI::restAPI_PutP25RID, this));
    m_dispatcher.match(FNE_GET_P25_RID_STATUS, true).get(REST_API_BIND(RESTAPI::restAPI_GetP25RIDStatus, this));
}

/* Helper to invalidate a host token. */

void RESTAPI::invalidateHostToken(const std::string host)
{
    auto token = std::find_if(m_authTokens.begin(), m_authTokens.end(), [&](const AuthTokenValueType& tok) { return tok.first == host; });
    if (token != m_authTokens.end()) {
        m_authTokens.erase(host);
    }
}

/* Helper to validate authentication for REST API. */

bool RESTAPI::validateAuth(const HTTPPayload& request, HTTPPayload& reply)
{
    std::string host = request.headers.find("RemoteHost");
    std::string headerToken = request.headers.find("X-DVM-Auth-Token");
#if DEBUG_HTTP_PAYLOAD
    ::LogDebugEx(LOG_REST, "RESTAPI::validateAuth()", "token, host = %s, token = %s", host.c_str(), headerToken.c_str());
#endif
    if (headerToken.empty()) {
        errorPayload(reply, "no authentication token", HTTPPayload::UNAUTHORIZED);
        return false;
    }

    for (auto& token : m_authTokens) {
#if DEBUG_HTTP_PAYLOAD
        ::LogDebugEx(LOG_REST, "RESTAPI::validateAuth()", "valid list, host = %s, token = %s", token.first.c_str(), std::to_string(token.second).c_str());
#endif
        if (token.first.compare(host) == 0) {
#if DEBUG_HTTP_PAYLOAD
            ::LogDebugEx(LOG_REST, "RESTAPI::validateAuth()", "storedToken = %s, passedToken = %s", std::to_string(token.second).c_str(), headerToken.c_str());
#endif
            if (std::to_string(token.second).compare(headerToken) == 0) {
                return true;
            } else {
                m_authTokens.erase(host); // devalidate host
                errorPayload(reply, "invalid authentication token", HTTPPayload::UNAUTHORIZED);
                LogError(LOG_REST, "invalid authentication token from host %s", host.c_str());
                return false;
            }
        }
    }

    errorPayload(reply, "illegal authentication token", HTTPPayload::UNAUTHORIZED);
    LogError(LOG_REST, "illegal authentication token from host %s", host.c_str());
    return false;
}

/* REST API endpoint; implements authentication request. */

void RESTAPI::restAPI_PutAuth(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    std::string host = request.headers.find("RemoteHost");
    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    // validate auth is a string within the JSON blob
    if (!req["auth"].is<std::string>()) {
        invalidateHostToken(host);
        errorPayload(reply, "password was not a valid string");
        return;
    }

    std::string auth = req["auth"].get<std::string>();
    if (auth.empty()) {
        invalidateHostToken(host);
        errorPayload(reply, "auth cannot be empty");
        return;
    }

    if (auth.size() != 64) {
        invalidateHostToken(host);
        errorPayload(reply, "auth must be 64 characters");
        return;
    }

    if (!(auth.find_first_not_of("0123456789abcdefABCDEF", 2) == std::string::npos)) {
        invalidateHostToken(host);
        errorPayload(reply, "auth contains invalid characters");
        return;
    }

    if (m_debug) {
        ::LogDebug(LOG_REST, "/auth auth = %s", auth.c_str());
    }

    const char* authPtr = auth.c_str();
    uint8_t* passwordHash = new uint8_t[32U];
    ::memset(passwordHash, 0x00U, 32U);

    for (uint8_t i = 0; i < 32U; i++) {
        char t[4] = {authPtr[0], authPtr[1], 0};
        passwordHash[i] = (uint8_t)::strtoul(t, NULL, 16);
        authPtr += 2 * sizeof(char);
    }

    if (m_debug) {
        Utils::dump("RESTAPI::restAPI_PutAuth(), Password Hash", passwordHash, 32U);
    }

    // compare hashes
    if (::memcmp(m_passwordHash, passwordHash, 32U) != 0) {
        invalidateHostToken(host);
        errorPayload(reply, "invalid password");
        LogError(LOG_REST, "failed authentication attempt from host %s", host.c_str());
        delete[] passwordHash;
        return;
    }

    delete[] passwordHash;

    invalidateHostToken(host);
    std::uniform_int_distribution<uint64_t> dist(DVM_RAND_MIN, DVM_REST_RAND_MAX);
    uint64_t salt = dist(m_random);

    m_authTokens[host] = salt;
    response["token"].set<std::string>(std::to_string(salt));
    reply.payload(response);
}

/* REST API endpoint; implements get version request. */

void RESTAPI::restAPI_GetVersion(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);
    response["version"].set<std::string>(std::string((__PROG_NAME__ " " __VER__ " (built " __BUILD__ ")")));

    reply.payload(response);
}

/* REST API endpoint; implements get status request. */

void RESTAPI::restAPI_GetStatus(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    yaml::Node systemConf = m_host->m_conf["system"];
    yaml::Node masterConf = m_host->m_conf["master"];
    {
        uint8_t state = FNE_STATE;
        response["state"].set<uint8_t>(state);
        response["dmrEnabled"].set<bool>(m_host->m_dmrEnabled);
        response["p25Enabled"].set<bool>(m_host->m_p25Enabled);
        response["nxdnEnabled"].set<bool>(m_host->m_nxdnEnabled);

        uint32_t peerId = masterConf["peerId"].as<uint32_t>();
        response["peerId"].set<uint32_t>(peerId);
    }

    reply.payload(response);
}

/*
** Peer Operations
*/

/* REST API endpoint; implements get peer query request. */

void RESTAPI::restAPI_GetPeerQuery(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::array peers = json::array();
    if (m_network != nullptr) {
        if (m_network->peerCount() > 0U) {
            for (const auto& entry : m_network->peersSnapshot()) {
                uint32_t peerId = entry.first;
                TrafficNetwork::PeerConnectionPtr peer = entry.second;
                if (peer != nullptr) {
                    if (m_debug) {
                        LogDebug(LOG_REST, "preparing PEER %u (%s) for REST API query", peerId, peer->address().c_str());
                    }

                    json::object peerObj = m_network->fneConnObject(peerId, peer.get());
                    peers.push_back(json::value(peerObj));
                }
            }
        }
        else {
            LogError(LOG_REST, "peer query failed, no peers connected to this FNE");
        }

        // report any peers from replica peers
        std::unordered_map<uint32_t, json::array> replicatedPeers = m_network->replicatedPeersSnapshot();
        if (!replicatedPeers.empty()) {
            for (const auto& entry : replicatedPeers) {
                json::array peerObjs = entry.second;
                if (entry.second.size() > 0) {
                    for (auto linkEntry : entry.second) {
                        if (linkEntry.is<json::object>()) {
                            peers.push_back(json::value(linkEntry));
                        }
                    }
                }
            }
        }
    }
    else {
        LogError(LOG_REST, "peer query failed, network not set up, no peers to return");
    }

    response["peers"].set<json::array>(peers);
    reply.payload(response);
}

/* REST API endpoint; implements get peer count request. */

void RESTAPI::restAPI_GetPeerCount(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::array peers = json::array();
    if (m_network != nullptr) {
        uint32_t count = static_cast<uint32_t>(m_network->peerCount());
        response["peerCount"].set<uint32_t>(count);
    }

    reply.payload(response);
}

/* Lists the active temporary diagnostic suppression ranges. */

void RESTAPI::restAPI_GetPeerDiagnostics(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply))
        return;
    if (m_network == nullptr) {
        errorPayload(reply, "Traffic network unavailable", HTTPPayload::SERVICE_UNAVAILABLE);
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    json::array rules;
    for (const auto& rule : m_network->peerDiagnosticRules().snapshot(now)) {
        json::object entry;
        entry["peerId"].set<uint32_t>(rule.first);
        entry["endPeerId"].set<uint32_t>(rule.last);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(rule.expires - now).count();
        const uint32_t remaining = static_cast<uint32_t>((ms + 999) / 1000);
        entry["remainingSeconds"].set<uint32_t>(remaining);
        rules.push_back(json::value(entry));
    }
    json::object response;
    setResponseDefaultStatus(response);
    response["rules"].set<json::array>(rules);
    reply.payload(response);
}

/* Updates a temporary diagnostic suppression range without changing peer state. */

void RESTAPI::restAPI_PutPeerDiagnostics(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply))
        return;
    if (m_network == nullptr) {
        errorPayload(reply, "Traffic network unavailable", HTTPPayload::SERVICE_UNAVAILABLE);
        return;
    }
    json::object req;
    if (!parseRequestBody(request, reply, req))
        return;

    // The JSON library's integer predicate also accepts fractional/negative numbers.
    // Validate the numeric value before converting to a protocol-width integer.
    const auto validInteger = [&req](const char* key, double minimum, double maximum) {
        if (!req[key].is<double>())
            return false;
        const double value = req[key].get<double>();
        return std::isfinite(value) && value >= minimum && value <= maximum && std::floor(value) == value;
    };
    if (!validInteger("peerId", 1.0, 999999998.0) ||
        !validInteger("endPeerId", 1.0, 999999998.0) ||
        !validInteger("durationSeconds", 0.0, 86400.0)) {
        errorPayload(reply, "Expected integer peerId/endPeerId (1..999999998) and durationSeconds (0..86400)");
        return;
    }
    const uint32_t first = static_cast<uint32_t>(req["peerId"].get<double>());
    const uint32_t last = static_cast<uint32_t>(req["endPeerId"].get<double>());
    const uint32_t seconds = static_cast<uint32_t>(req["durationSeconds"].get<double>());
    if (last < first) {
        errorPayload(reply, "endPeerId must be at least peerId");
        return;
    }
    if (!m_network->peerDiagnosticRules().update(first, last, seconds)) {
        errorPayload(reply, "Diagnostic suppression rule capacity exceeded");
        return;
    }
    LogInfoEx(LOG_REST, "Peer diagnostics, range %u-%u, duration %u seconds (0 resumes)", first, last, seconds);
    errorPayload(reply, "OK", HTTPPayload::OK);
}

/* REST API endpoint; implements get peer reset request. */

void RESTAPI::restAPI_PutPeerReset(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    if (!req["peerId"].is<uint32_t>()) {
        errorPayload(reply, "peerId was not a valid integer");
        return;
    }

    uint32_t peerId = req["peerId"].get<uint32_t>();

    LogInfoEx(LOG_REST, "PEER %u, attempting to reset connection", peerId);
    m_network->resetPeer(peerId);
}

/* REST API endpoint; implements put reset upstream peer connection request.*/

void RESTAPI::restAPI_PutPeerResetConn(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    if (!req["peerId"].is<uint32_t>()) {
        errorPayload(reply, "peerId was not a valid integer");
        return;
    }

    uint32_t peerId = req["peerId"].get<uint32_t>();

    if (m_host->m_peerNetworks.size() > 0) {
        for (auto peer : m_host->m_peerNetworks) {
            if (peer.second != nullptr) {
                if (peer.second->getPeerId() == peerId) {
                    LogInfoEx(LOG_REST, "PEER %u, request to reset upstream peer connection", peerId);
                    
                    peer.second->clearDuplicateConnFlag();

                    peer.second->close();
                    peer.second->open();
                    break;
                }
            }
        }
    }
}

/* REST API endpoint; implements get peer list query request. */

void RESTAPI::restAPI_GetPeerList(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::array peers = json::array();
    if (m_peerListLookup != nullptr) {
        if (m_peerListLookup->table().size() > 0) {
            for (auto entry : m_peerListLookup->table()) {
                json::object peerObj = json::object();

                uint32_t peerId = entry.first;
                std::string peerAlias = entry.second.peerAlias();
                bool peerPassword = !entry.second.peerPassword().empty();   // True if password is not empty, otherwise false
                bool peerReplica = entry.second.peerReplica();
                bool canRequestKeys = entry.second.canRequestKeys();
                bool canIssueInhibit = entry.second.canIssueInhibit();
                bool hasCallPriority = entry.second.hasCallPriority();
                bool telephoneInterconnect = entry.second.telephoneInterconnect();
                bool allowUnitToUnit = entry.second.allowUnitToUnit();
                peerObj["peerId"].set<uint32_t>(peerId);
                peerObj["peerAlias"].set<std::string>(peerAlias);
                peerObj["peerPassword"].set<bool>(peerPassword);
                peerObj["peerReplica"].set<bool>(peerReplica);
                peerObj["canRequestKeys"].set<bool>(canRequestKeys);
                peerObj["canIssueInhibit"].set<bool>(canIssueInhibit);
                peerObj["hasCallPriority"].set<bool>(hasCallPriority);
                peerObj["telephoneInterconnect"].set<bool>(telephoneInterconnect);
                peerObj["allowUnitToUnit"].set<bool>(allowUnitToUnit);
                peers.push_back(json::value(peerObj));
            }
        }
    }

    response["peers"].set<json::array>(peers);
    reply.payload(response);
}

/* REST API endpoint; implements put peer add request. */

void RESTAPI::restAPI_PutPeerAdd(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    // Validate peer ID (required)
    if (!req["peerId"].is<uint32_t>()) {
        errorPayload(reply, "peerId was not a valid integer");
        return;
    }
    // Get
    uint32_t peerId = req["peerId"].get<uint32_t>();

    // Get peer alias (optional)
    std::string peerAlias = "";
    if (req.find("peerAlias") != req.end()) {
        // Validate
        if (!req["peerAlias"].is<std::string>()) {
            errorPayload(reply, "peerAlias was not a valid string");
            return;
        }
        // Get
        peerAlias = req["peerAlias"].get<std::string>();
    }

    // Get peer password (optional)
    std::string peerPassword = "";
    if (req.find("peerPassword") != req.end()) {
        // Validate
        if (!req["peerPassword"].is<std::string>()) {
            errorPayload(reply, "peerPassword was not a valid string");
            return;
        }
        // Get
        peerPassword = req["peerPassword"].get<std::string>();
    }

    // Get peer link setting (optional)
    bool peerReplica = false;
    if (req.find("peerReplica") != req.end()) {
        // Validate
        if (!req["peerReplica"].is<bool>()) {
            errorPayload(reply, "peerReplica was not a valid boolean");
            return;
        }
        // Get
        peerReplica = req["peerReplica"].get<bool>();
    }

    // Get canRequestKeys
    bool canRequestKeys = false;
    if (req.find("canRequestKeys") != req.end()) {
        // Validate
        if (!req["canRequestKeys"].is<bool>()) {
            errorPayload(reply, "canRequestKeys was not a valid boolean");
            return;
        }
        // Get
        canRequestKeys = req["canRequestKeys"].get<bool>();
    }

    // Get canIssueInhibit
    bool canIssueInhibit = false;
    if (req.find("canIssueInhibit") != req.end()) {
        // Validate
        if (!req["canIssueInhibit"].is<bool>()) {
            errorPayload(reply, "canIssueInhibit was not a valid boolean");
            return;
        }
        // Get
        canIssueInhibit = req["canIssueInhibit"].get<bool>();
    }

    // Get hasCallPriority
    bool hasCallPriority = false;
    if (req.find("hasCallPriority") != req.end()) {
        // Validate
        if (!req["hasCallPriority"].is<bool>()) {
            errorPayload(reply, "hasCallPriority was not a valid boolean");
            return;
        }
        // Get
        hasCallPriority = req["hasCallPriority"].get<bool>();
    }

    // Get telephoneInterconnect
    bool telephoneInterconnect = false;
    if (req.find("telephoneInterconnect") != req.end()) {
        // Validate
        if (!req["telephoneInterconnect"].is<bool>()) {
            errorPayload(reply, "telephoneInterconnect was not a valid boolean");
            return;
        }
        // Get
        telephoneInterconnect = req["telephoneInterconnect"].get<bool>();
    }

    // Get allowUnitToUnit
    bool allowUnitToUnit = true;
    if (req.find("allowUnitToUnit") != req.end()) {
        if (!req["allowUnitToUnit"].is<bool>()) {
            errorPayload(reply, "allowUnitToUnit was not a valid boolean");
            return;
        }

        allowUnitToUnit = req["allowUnitToUnit"].get<bool>();
    }

    PeerId entry = PeerId(peerId, peerAlias, peerPassword, false);

    // Set additional values
    entry.peerReplica(peerReplica);
    entry.canRequestKeys(canRequestKeys);
    entry.canIssueInhibit(canIssueInhibit);
    entry.hasCallPriority(hasCallPriority);
    entry.telephoneInterconnect(telephoneInterconnect);
    entry.allowUnitToUnit(allowUnitToUnit);

    LogInfoEx(LOG_REST, "request to add peer ACL, peerId = %u", peerId);

    m_peerListLookup->addEntry(peerId, entry);
}

/* REST API endpoint; implements put peer delete request. */

void RESTAPI::restAPI_PutPeerDelete(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    if (!req["peerId"].is<uint32_t>()) {
        errorPayload(reply, "peerId was not a valid integer");
        return;
    }

    uint32_t peerId = req["peerId"].get<uint32_t>();

    LogInfoEx(LOG_REST, "request to delete peer ACL, peerId = %u", peerId);

    m_peerListLookup->eraseEntry(peerId);
}

/* REST API endpoint; implements put peer list commit request. */

void RESTAPI::restAPI_GetPeerCommit(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    LogInfoEx(LOG_REST, "request to commit and save peer ACLs");
    m_peerListLookup->commit();

    reply.payload(response);
}

/* REST API endpoint; implements put peer NAK request. */

void RESTAPI::restAPI_PutPeerNAKByPeerId(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    if (!req["peerId"].is<uint32_t>()) {
        errorPayload(reply, "peerId was not a valid integer");
        return;
    }

    uint32_t peerId = req["peerId"].get<uint32_t>();

    if (!req["tag"].is<std::string>()) {
        errorPayload(reply, "tag was not a valid string");
        return;
    }

    std::string tag = req["tag"].get<std::string>();

    if (!req["reason"].is<uint32_t>()) {
        errorPayload(reply, "reason was not a valid integer");
        return;
    }

    uint32_t reasonCode = req["reason"].get<uint32_t>();

    LogInfoEx(LOG_REST, "sending NAK to %u, peerId = %u, tag = %s, reason = %u", peerId, peerId, tag.c_str(), reasonCode);
    m_network->writePeerNAK(peerId, m_network->createStreamId(), tag.c_str(), (NET_CONN_NAK_REASON)reasonCode);
}

/* REST API endpoint; implements put peer NAK request. */

void RESTAPI::restAPI_PutPeerNAKByAddress(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    if (!req["address"].is<std::string>()) {
        errorPayload(reply, "address was not a valid string");
        return;
    }

    std::string address = req["address"].get<std::string>();

    if (!req["port"].is<uint16_t>()) {
        errorPayload(reply, "port was not a valid integer");
        return;
    }

    uint16_t port = req["port"].get<uint16_t>();

    if (!req["peerId"].is<uint32_t>()) {
        errorPayload(reply, "peerId was not a valid integer");
        return;
    }

    uint32_t peerId = req["peerId"].get<uint32_t>();

    if (!req["tag"].is<std::string>()) {
        errorPayload(reply, "tag was not a valid string");
        return;
    }

    std::string tag = req["tag"].get<std::string>();

    if (!req["reason"].is<uint32_t>()) {
        errorPayload(reply, "reason was not a valid integer");
        return;
    }

    uint32_t reasonCode = req["reason"].get<uint32_t>();

    sockaddr_storage addr;
    uint32_t addrLen;

    udp::Socket::lookup(address, port, addr, addrLen);

    LogInfoEx(LOG_REST, "sending NAK to %s:%u, peerId = %u, tag = %s, reason = %u", address.c_str(), port, peerId, tag.c_str(), reasonCode);
    m_network->writePeerNAK(peerId, tag.c_str(), (NET_CONN_NAK_REASON)reasonCode, addr, addrLen);
}

/*
** Radio ID Operations
*/

/* REST API endpoint; implements get radio ID query request. */

void RESTAPI::restAPI_GetRIDQuery(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::array rids = json::array();
    if (m_ridLookup != nullptr) {
        if (m_ridLookup->table().size() > 0) {
            for (auto entry : m_ridLookup->table()) {
                json::object ridObj = json::object();

                uint32_t rid = entry.first;
                ridObj["id"].set<uint32_t>(rid);
                bool enabled = entry.second.radioEnabled();
                ridObj["enabled"].set<bool>(enabled);
                std::string alias = entry.second.radioAlias();
                ridObj["alias"].set<std::string>(alias);
                bool canRequestKeys = entry.second.canRequestKeys();
                ridObj["canRequestKeys"].set<bool>(canRequestKeys);
                bool canRekey = entry.second.canRekey();
                ridObj["canRekey"].set<bool>(canRekey);
                json::array allowedKIds = json::array();
                std::vector<uint16_t> kIds = entry.second.allowedKIds();
                for (uint16_t kId : kIds) {
                    allowedKIds.push_back(json::value((double)kId));
                }
                ridObj["allowedKIds"].set<json::array>(allowedKIds);

                rids.push_back(json::value(ridObj));
            }
        }
    }

    response["rids"].set<json::array>(rids);
    reply.payload(response);
}

/* REST API endpoint; implements put radio ID add request. */

void RESTAPI::restAPI_PutRIDAdd(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    if (!req["rid"].is<uint32_t>()) {
        errorPayload(reply, "rid was not a valid integer");
        return;
    }

    uint32_t rid = req["rid"].get<uint32_t>();

    if (!req["enabled"].is<bool>()) {
        errorPayload(reply, "enabled was not a valid boolean");
        return;
    }

    bool enabled = req["enabled"].get<bool>();

    std::string alias = "";
    // Check if we were provided an alias in the request
    if (req.find("alias") != req.end()) {
        alias = req["alias"].get<std::string>();
    }

    bool canRequestKeys = false;
    if (req.find("canRequestKeys") != req.end()) {
        if (!req["canRequestKeys"].is<bool>()) {
            errorPayload(reply, "canRequestKeys was not a valid boolean");
            return;
        }

        canRequestKeys = req["canRequestKeys"].get<bool>();
    }

    bool canRekey = false;
    if (req.find("canRekey") != req.end()) {
        if (!req["canRekey"].is<bool>()) {
            errorPayload(reply, "canRekey was not a valid boolean");
            return;
        }

        canRekey = req["canRekey"].get<bool>();
    }

    std::vector<uint16_t> allowedKIds;
    if (req.find("allowedKIds") != req.end()) {
        if (!req["allowedKIds"].is<json::array>()) {
            errorPayload(reply, "allowedKIds was not a valid JSON array");
            return;
        }

        json::array kIdArray = req["allowedKIds"].get<json::array>();
        for (auto entry : kIdArray) {
            if (!entry.is<uint32_t>()) {
                errorPayload(reply, "allowedKIds entry was not a valid number");
                return;
            }

            uint32_t value = entry.get<uint32_t>();
            if (value > 0xFFFFU) {
                errorPayload(reply, "allowedKIds entry exceeded 16-bit key id range");
                return;
            }

            allowedKIds.push_back((uint16_t)value);
        }
    }

    LogInfoEx(LOG_REST, "request to add RID ACL, rid = %u", rid);

    // The addEntry function will automatically update an existing entry, so no need to check for an exisitng one here
    m_ridLookup->addEntry(rid, enabled, alias, "", canRequestKeys, canRekey, allowedKIds);
/*    
    if (m_network != nullptr) {
        m_network->m_forceListUpdate = true;
    }
*/    
}

/* REST API endpoint; implements put radio ID delete request. */

void RESTAPI::restAPI_PutRIDDelete(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    if (!req["rid"].is<uint32_t>()) {
        errorPayload(reply, "rid was not a valid integer");
        return;
    }

    uint32_t rid = req["rid"].get<uint32_t>();

    RadioId radioId = m_ridLookup->find(rid);
    if (radioId.radioDefault()) {
        errorPayload(reply, "failed to find specified RID to delete");
        return;
    }

    LogInfoEx(LOG_REST, "request to delete RID ACL, rid = %u", rid);

    m_ridLookup->eraseEntry(rid);
/*    
    if (m_network != nullptr) {
        m_network->m_forceListUpdate = true;
    }
*/    
}

/* REST API endpoint; implements put radio ID commit request. */

void RESTAPI::restAPI_GetRIDCommit(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    LogInfoEx(LOG_REST, "request to commit and save RID ACLs");
    m_ridLookup->commit();

    reply.payload(response);
}

/*
** Radio Alias Operations
*/

/* REST API endpoint; implements get radio alias query request. */

void RESTAPI::restAPI_GetRAQuery(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::array rids = json::array();
    if (m_ridAliasLookup != nullptr) {
        if (m_ridAliasLookup->table().size() > 0) {
            for (auto entry : m_ridAliasLookup->table()) {
                json::object ridObj = json::object();

                uint32_t rid = entry.first;
                ridObj["id"].set<uint32_t>(rid);
                std::string alias = entry.second;
                ridObj["alias"].set<std::string>(alias);

                rids.push_back(json::value(ridObj));
            }
        }
    }

    response["rids"].set<json::array>(rids);
    reply.payload(response);
}

/* REST API endpoint; implements put radio alias add request. */

void RESTAPI::restAPI_PutRAAdd(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    if (!req["rid"].is<uint32_t>()) {
        errorPayload(reply, "rid was not a valid integer");
        return;
    }

    if (!req["alias"].is<std::string>()) {
        errorPayload(reply, "alias was not a valid string");
        return;
    }

    uint32_t rid = req["rid"].get<uint32_t>();
    std::string alias = req["alias"].get<std::string>();

    LogInfoEx(LOG_REST, "request to add RID alias, rid = %u, alias= %s", rid, alias.c_str());

    // The addEntry function will automatically update an existing entry, so no need to check for an exisitng one here
    m_ridAliasLookup->addEntry(rid, alias);
}

/* REST API endpoint; implements put radio alias delete request. */

void RESTAPI::restAPI_PutRADelete(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    if (!req["rid"].is<uint32_t>()) {
        errorPayload(reply, "rid was not a valid integer");
        return;
    }

    uint32_t rid = req["rid"].get<uint32_t>();

    std::string alias = m_ridAliasLookup->find(rid);
    if (alias == "SYSTEM" || alias == "UNKNOWN") {
        errorPayload(reply, "failed to find specified RID alias to delete");
        return;
    }

    LogInfoEx(LOG_REST, "request to delete RID alias, rid = %u", rid);

    m_ridAliasLookup->eraseEntry(rid);
}

/* REST API endpoint; implements put radio alias commit request. */

void RESTAPI::restAPI_GetRACommit(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    LogInfoEx(LOG_REST, "request to commit and save RID aliases");
    m_ridAliasLookup->commit();

    reply.payload(response);
}

/*
** Talkgroup Operations
*/

/* REST API endpoint; implements get talkgroup ID query request. */

void RESTAPI::restAPI_GetTGQuery(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::array tgs = json::array();
    if (m_tidLookup != nullptr) {
        if (m_tidLookup->groupVoice().size() > 0) {
            for (auto entry : m_tidLookup->groupVoice()) {
                json::object tg = tgToJson(entry);
                tgs.push_back(json::value(tg));
            }
        }
    }

    response["tgs"].set<json::array>(tgs);
    reply.payload(response);
}

/* REST API endpoint; implements put talkgroup ID add request. */

void RESTAPI::restAPI_PutTGAdd(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    TalkgroupRuleGroupVoice groupVoice = jsonToTG(req, reply);
    if (groupVoice.isInvalid()) {
        ::LogError(LOG_REST, "Unable to parse TG JSON from REST TgAdd");
        return;
    }

    std::string groupName = groupVoice.name();
    uint32_t tgId = groupVoice.source().tgId();
    uint8_t tgSlot = groupVoice.source().tgSlot();
    bool active = groupVoice.config().active();
    bool parrot = groupVoice.config().parrot();

    uint32_t incCount = groupVoice.config().inclusion().size();
    uint32_t excCount = groupVoice.config().exclusion().size();
    uint32_t rewrCount = groupVoice.config().rewrite().size();
    uint32_t prefCount = groupVoice.config().preferred().size();

    if (incCount > 0 && excCount > 0) {
        ::LogWarning(LOG_REST, "Talkgroup (%s) defines both inclusions and exclusions! Inclusions take precedence and exclusions will be ignored.", groupName.c_str());
    }

    ::LogInfoEx(LOG_REST, "request to add TGID ACL");
    ::LogInfoEx(LOG_REST, "Talkgroup NAME: %s SRC_TGID: %u SRC_TS: %u ACTIVE: %u PARROT: %u INCLUSIONS: %u EXCLUSIONS: %u REWRITES: %u PREFERRED: %u", groupName.c_str(), tgId, tgSlot, active, parrot, incCount, excCount, rewrCount, prefCount);

    m_tidLookup->addEntry(groupVoice);
/*    
    if (m_network != nullptr) {
        m_network->m_forceListUpdate = true;
    }
*/    
}

/* REST API endpoint; implements put talkgroup ID delete request. */

void RESTAPI::restAPI_PutTGDelete(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    // validate state is a string within the JSON blob
    if (!req["tgid"].is<uint32_t>()) {
        errorPayload(reply, "tgid was not a valid integer");
        return;
    }

    // Validate slot
    if (!req["slot"].is<uint8_t>()) {
        errorPayload(reply, "slot was not a valid char");
    }

    uint32_t tgid = req["tgid"].get<uint32_t>();
    uint8_t slot = req["slot"].get<uint8_t>();

    TalkgroupRuleGroupVoice groupVoice = m_tidLookup->find(tgid, slot);
    if (groupVoice.isInvalid()) {
        errorPayload(reply, "failed to find specified TGID to delete");
        return;
    }

    ::LogInfoEx(LOG_REST, "request to delete TGID ACL, tgid = %u, slot = %u", tgid, slot);
    m_tidLookup->eraseEntry(groupVoice.source().tgId(), groupVoice.source().tgSlot());
/*    
    if (m_network != nullptr) {
        m_network->m_forceListUpdate = true;
    }
*/    
}

/* REST API endpoint; implements put talkgroup ID commit request. */

void RESTAPI::restAPI_GetTGCommit(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    LogInfoEx(LOG_REST, "request to commit and save TGID ACLs");
    if(!m_tidLookup->commit()) {
        errorPayload(reply, "failed to write new TGID file");
        return;
    }

    reply.payload(response);
}

/*
** Adjacent Site Map Operations
*/

/* REST API endpoint; implements get adjacent site map query request. */

void RESTAPI::restAPI_GetAdjMapList(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::array peers = json::array();
    if (m_adjSiteMapLookup != nullptr) {
        if (m_adjSiteMapLookup->adjPeerMap().size() > 0) {
            for (auto entry : m_adjSiteMapLookup->adjPeerMap()) {
                json::object peerObj = json::object();

                uint32_t peerId = entry.peerId();
                peerObj["peerId"].set<uint32_t>(peerId);

                json::array neighbors = json::array();
                std::vector<uint32_t> neighbor = entry.neighbors();
                if (neighbor.size() > 0) {
                    for (auto neighEntry : neighbor) {
                        uint32_t peerId = neighEntry;
                        neighbors.push_back(json::value((double)peerId));
                    }
                }
                peerObj["neighbors"].set<json::array>(neighbors);
                peers.push_back(json::value(peerObj));
            }
        }
    }

    response["peers"].set<json::array>(peers);
    reply.payload(response);
}

/* REST API endpoint; implements put adjacent site map add request. */

void RESTAPI::restAPI_PutAdjMapAdd(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    // Validate peer ID (required)
    if (!req["peerId"].is<uint32_t>()) {
        errorPayload(reply, "peerId was not a valid integer");
        return;
    }

    // get
    AdjPeerMapEntry entry = AdjPeerMapEntry();
    uint32_t peerId = req["peerId"].get<uint32_t>();
    entry.peerId(peerId);

    if (!req["neighbors"].is<json::array>()) {
        errorPayload(reply, "Peer \"neighbors\" was not a valid JSON array");
        LogDebug(LOG_REST,  "Peer \"neighbors\" was not a valid JSON array");
        return;
    }
    json::array neighbors = req["neighbors"].get<json::array>();

    std::vector<uint32_t> neighbor = std::vector<uint32_t>();
    if (neighbors.size() > 0) {
        for (auto neighEntry : neighbors) {
            if (!neighEntry.is<uint32_t>()) {
                errorPayload(reply, "Peer neighbor value was not a valid number");
                LogDebug(LOG_REST,  "Peer neighbor value was not a valid number (was %s)", neighEntry.to_type().c_str());
                return;
            }

            neighbor.push_back(neighEntry.get<uint32_t>());
        }
        entry.neighbors(neighbor);
    }

    LogInfoEx(LOG_REST, "request to add adjacent site map entry, peerId = %u", peerId);
    m_adjSiteMapLookup->addEntry(entry);
}

/* REST API endpoint; implements put adjacent site map delete request. */

void RESTAPI::restAPI_PutAdjMapDelete(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    errorPayload(reply, "OK", HTTPPayload::OK);

    if (!req["peerId"].is<uint32_t>()) {
        errorPayload(reply, "peerId was not a valid integer");
        return;
    }

    uint32_t peerId = req["peerId"].get<uint32_t>();

    LogInfoEx(LOG_REST, "request to delete adjacent site map entry, peerId = %u", peerId);
    m_adjSiteMapLookup->eraseEntry(peerId);
}

/* REST API endpoint; implements put adjacent site map commit request. */

void RESTAPI::restAPI_GetAdjMapCommit(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    LogInfoEx(LOG_REST, "request to commit and save adjacent site map");
    m_adjSiteMapLookup->commit();

    reply.payload(response);
}

/*
** Crypto Key Container Operations
*/

/* REST API endpoint; queries the current list of loaded crypto keys */

void RESTAPI::restAPI_GetCryptoKeyList(const HTTPPayload& request, HTTPPayload& reply, const restapi::RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::array keys = json::array();

    if (m_cryptoLookup != nullptr) {
        if (m_cryptoLookup->keys().size() > 0) {
            for (auto entry : m_cryptoLookup->keys()) {
                json::object keyObj = json::object();

                uint8_t algId = entry.algId();
                uint32_t kId = entry.kId();
                std::string name = entry.name();
                uint32_t sln = entry.sln();

                keyObj["algId"].set<uint8_t>(algId);
                keyObj["keyId"].set<uint32_t>(kId);
                keyObj["name"].set<std::string>(name);
                keyObj["sln"].set<uint32_t>(sln);

                keys.push_back(json::value(keyObj));
            }
        }
    }

    response["keys"].set<json::array>(keys);
    LogInfoEx(LOG_REST, "request to list loaded crypto keys");
    reply.payload(response);
}

/*
** Refresh and Statistics/Metadata Operations
*/

/* */

void RESTAPI::restAPI_GetForceUpdate(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    LogInfoEx(LOG_REST, "request to force peer list update");
    if (m_network != nullptr) {
        m_network->m_forceListUpdate = true;
    }

    reply.payload(response);
}

/* REST API endpoint; implements get reload talkgroup ID list request. */

void RESTAPI::restAPI_GetReloadTGs(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    if (m_tidLookup != nullptr) {
        m_tidLookup->reload();
    }

    reply.payload(response);
}

/* REST API endpoint; implements get reload radio ID list request. */

void RESTAPI::restAPI_GetReloadRIDs(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    if (m_ridLookup != nullptr) {
        m_ridLookup->reload();
    }

    reply.payload(response);
}

/* REST API endpoint; implements get reload peer list request. */

void RESTAPI::restAPI_GetReloadPeerList(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    if (m_peerListLookup != nullptr) {
        m_peerListLookup->reload();
    }

    reply.payload(response);
}

/* REST API endpoint; implements get reload crypto container request. */

void RESTAPI::restAPI_GetReloadCrypto(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    if (m_network != nullptr) {
        m_network->m_cryptoLookup->reload();
    }

    reply.payload(response);
}

/* REST API endpoint; implements get statistics request. */

void RESTAPI::restAPI_GetStats(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    if (m_network != nullptr) {
        // peer statistics (right now this is just a list of connected peers)
        json::array peerStats = json::array();
        if (m_network->peerCount() > 0U) {
            for (const auto& entry : m_network->peersSnapshot()) {
                uint32_t peerId = entry.first;
                TrafficNetwork::PeerConnectionPtr peer = entry.second;
                if (peer != nullptr) {
                    json::object peerObj = json::object();
                    peerObj["peerId"].set<uint32_t>(peerId);
                    uint32_t masterId = peer->masterId();
                    peerObj["masterId"].set<uint32_t>(masterId);

                    peerObj["address"].set<std::string>(peer->address());
                    uint16_t port = peer->port();
                    peerObj["port"].set<uint16_t>(port);

                    // format last ping into human readable form
                    {
                        std::chrono::milliseconds lastPing(peer->lastPing());
                        std::chrono::system_clock::time_point tp = std::chrono::system_clock::time_point() + lastPing;
                        std::time_t lastPingTime = std::chrono::system_clock::to_time_t(tp);

                        char timeBuf[26];
                        ::memset(timeBuf, 0x00U, 26);
#if defined(_WIN32)
                        ::ctime_s(timeBuf, 26, &lastPingTime);
#else
                        ::ctime_r(&lastPingTime, timeBuf);
#endif
                        // remove newline character from ctime output
                        std::string timeStr = std::string(timeBuf);
                        timeStr.erase(std::remove(timeStr.begin(), timeStr.end(), '\n'), timeStr.end());
                        peerObj["lastPing"].set<std::string>(timeStr);
                    }

                    uint32_t pingsReceived = peer->pingsReceived();
                    peerObj["pingsReceived"].set<uint32_t>(pingsReceived);
                    uint32_t missedMetadataUpdates = peer->missedMetadataUpdates();
                    peerObj["missedMetadataUpdates"].set<uint32_t>(missedMetadataUpdates);

                    bool isNeighbor = (peer->peerClass() == PEER_CONN_CLASS_NEIGHBOR);
                    bool isReplica = peer->isReplica();
                    bool isSysView = (peer->peerClass() == PEER_CONN_CLASS_SYSVIEW);
                    bool isConsole = (peer->peerClass() == PEER_CONN_CLASS_CONSOLE);
                    peerObj["isConsole"].set<bool>(isConsole);
                    peerObj["isSysView"].set<bool>(isSysView);
                    peerObj["isNeighbor"].set<bool>(isNeighbor);
                    peerObj["isReplica"].set<bool>(isReplica);

                    peerStats.push_back(json::value(peerObj));
                }
            }
        }
        response["peerStats"].set<json::array>(peerStats);

        // table load statistics
        json::object tableLastLoad = json::object();

        // RID table load time
        {
            // format last load time into human readable form
            std::chrono::milliseconds lastLoad(m_network->m_ridLookup->lastLoadTime());
            std::chrono::system_clock::time_point tp = std::chrono::system_clock::time_point() + lastLoad;
            std::time_t lastLoadTime = std::chrono::system_clock::to_time_t(tp);

            char timeBuf[26];
            ::memset(timeBuf, 0x00U, 26);
#if defined(_WIN32)
            ::ctime_s(timeBuf, 26, &lastLoadTime);
#else
            ::ctime_r(&lastLoadTime, timeBuf);
#endif
            // remove newline character from ctime output
            std::string timeStr = std::string(timeBuf);
            timeStr.erase(std::remove(timeStr.begin(), timeStr.end(), '\n'), timeStr.end());
            tableLastLoad["ridLastLoadTime"].set<std::string>(timeStr);
        }

        // talkgroup table load time
        {
            // format last load time into human readable form
            std::chrono::milliseconds lastLoad(m_network->m_tidLookup->lastLoadTime());
            std::chrono::system_clock::time_point tp = std::chrono::system_clock::time_point() + lastLoad;
            std::time_t lastLoadTime = std::chrono::system_clock::to_time_t(tp);

            char timeBuf[26];
            ::memset(timeBuf, 0x00U, 26);
#if defined(_WIN32)
            ::ctime_s(timeBuf, 26, &lastLoadTime);
#else
            ::ctime_r(&lastLoadTime, timeBuf);
#endif
            // remove newline character from ctime output
            std::string timeStr = std::string(timeBuf);
            timeStr.erase(std::remove(timeStr.begin(), timeStr.end(), '\n'), timeStr.end());
            tableLastLoad["tgLastLoadTime"].set<std::string>(timeStr);
        }

        // peer list table load time
        {
            // format last load time into human readable form
            std::chrono::milliseconds lastLoad(m_peerListLookup->lastLoadTime());
            std::chrono::system_clock::time_point tp = std::chrono::system_clock::time_point() + lastLoad;
            std::time_t lastLoadTime = std::chrono::system_clock::to_time_t(tp);

            char timeBuf[26];
            ::memset(timeBuf, 0x00U, 26);
#if defined(_WIN32)
            ::ctime_s(timeBuf, 26, &lastLoadTime);
#else
            ::ctime_r(&lastLoadTime, timeBuf);
#endif
            // remove newline character from ctime output
            std::string timeStr = std::string(timeBuf);
            timeStr.erase(std::remove(timeStr.begin(), timeStr.end(), '\n'), timeStr.end());
            tableLastLoad["peerListLastLoadTime"].set<std::string>(timeStr);
        }

        // adjacent site map table load time
        {
            // format last load time into human readable form
            std::chrono::milliseconds lastLoad(m_adjSiteMapLookup->lastLoadTime());
            std::chrono::system_clock::time_point tp = std::chrono::system_clock::time_point() + lastLoad;
            std::time_t lastLoadTime = std::chrono::system_clock::to_time_t(tp);

            char timeBuf[26];
            ::memset(timeBuf, 0x00U, 26);
#if defined(_WIN32)
            ::ctime_s(timeBuf, 26, &lastLoadTime);
#else
            ::ctime_r(&lastLoadTime, timeBuf);
#endif
            // remove newline character from ctime output
            std::string timeStr = std::string(timeBuf);
            timeStr.erase(std::remove(timeStr.begin(), timeStr.end(), '\n'), timeStr.end());
            tableLastLoad["adjSiteMapLastLoadTime"].set<std::string>(timeStr);
        }

        // crypto key table load time
        {
            // format last load time into human readable form
            std::chrono::milliseconds lastLoad(m_cryptoLookup->lastLoadTime());
            std::chrono::system_clock::time_point tp = std::chrono::system_clock::time_point() + lastLoad;
            std::time_t lastLoadTime = std::chrono::system_clock::to_time_t(tp);

            char timeBuf[26];
            ::memset(timeBuf, 0x00U, 26);
#if defined(_WIN32)
            ::ctime_s(timeBuf, 26, &lastLoadTime);
#else
            ::ctime_r(&lastLoadTime, timeBuf);
#endif
            // remove newline character from ctime output
            std::string timeStr = std::string(timeBuf);
            timeStr.erase(std::remove(timeStr.begin(), timeStr.end(), '\n'), timeStr.end());
            tableLastLoad["cryptoKeyLastLoadTime"].set<std::string>(timeStr);
        }
        response["tableLastLoad"].set<json::object>(tableLastLoad);

        // total calls processed
        uint32_t totalCallsProcessed = (uint32_t)TrafficNetwork::MetricsLogging::getTotalCallsProcessed();
        response["totalCallsProcessed"].set<uint32_t>(totalCallsProcessed);
        uint32_t totalCallCollisions = (uint32_t)TrafficNetwork::MetricsLogging::getTotalCallCollisions();
        response["totalCallCollisions"].set<uint32_t>(totalCallCollisions);
        uint32_t totalCallSwitches = (uint32_t)TrafficNetwork::MetricsLogging::getTotalCallSwitches();
        response["totalCallSwitches"].set<uint32_t>(totalCallSwitches);
        int32_t totalActiveCalls = TrafficNetwork::MetricsLogging::getTotalActiveCalls();
        response["totalActiveCalls"].set<int32_t>(totalActiveCalls);

        // table totals
        uint32_t ridTotalEntries = m_network->m_ridLookup->table().size();
        response["ridTotalEntries"].set<uint32_t>(ridTotalEntries);
        uint32_t tgTotalEntries = m_network->m_tidLookup->groupVoice().size();
        response["tgTotalEntries"].set<uint32_t>(tgTotalEntries);
        uint32_t peerListTotalEntries = m_peerListLookup->table().size();
        response["peerListTotalEntries"].set<uint32_t>(peerListTotalEntries);
        uint32_t adjSiteMapTotalEntries = m_adjSiteMapLookup->adjPeerMap().size();
        response["adjSiteMapTotalEntries"].set<uint32_t>(adjSiteMapTotalEntries);
        uint32_t cryptoKeyTotalEntries = m_cryptoLookup->keys().size();
        response["cryptoKeyTotalEntries"].set<uint32_t>(cryptoKeyTotalEntries);
    }

    reply.payload(response);
}

/* REST API endpoint; reports passive FNE health information. */

void RESTAPI::restAPI_GetHealth(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::object health = json::object();
    json::array reasonCodes = json::array();
    json::array reasons = json::array();

    const uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const auto ageMs = [now](uint64_t timestamp) -> uint64_t {
        return timestamp == 0U || timestamp > now ? 0U : now - timestamp;
    };

    const uint32_t localFneId = m_network != nullptr ? m_network->m_peerId : 0U;
    health["fneId"].set<uint32_t>(localFneId);
    health["observedAtMs"].set<uint64_t>(now);

    json::object process = json::object();
    process["status"].set<std::string>(HEALTH_HEALTHY);
    const bool restApiResponsive = true;
    process["restApiResponsive"].set<bool>(restApiResponsive);
    health["process"].set<json::object>(process);

    // check if the traffic network is available and healthy
    if (m_network == nullptr) {
        health["overall"].set<std::string>(HEALTH_FAILED);
        reasonCodes.push_back(json::value(HEALTH_REASON_TRAFFIC_NETWORK_UNAVAILABLE));
        reasons.push_back(json::value("traffic network is not initialized"));

        health["reasonCodes"].set<json::array>(reasonCodes);
        health["reasons"].set<json::array>(reasons);
        response["health"].set<json::object>(health);
        reply.payload(response);

        return;
    }

    const uint64_t loopStallThreshold = 5000U;
    const uint64_t trafficEpoch = m_network->m_healthDataPlaneEpoch.load(std::memory_order_relaxed);
    const uint64_t trafficLastTick = m_network->m_healthLastDataPlaneTick.load(std::memory_order_relaxed);
    const uint64_t trafficTickAge = ageMs(trafficLastTick);
    const bool trafficPlaneInitializing = trafficLastTick == 0U;
    const bool trafficPlaneStalled = !trafficPlaneInitializing && trafficTickAge > loopStallThreshold;

    network::MetadataNetwork* mdNetwork = m_host->m_mdNetwork;
    const bool metadataUnavailable = mdNetwork == nullptr;
    const uint64_t metadataEpoch = metadataUnavailable ? 0U : mdNetwork->m_healthDataPlaneEpoch.load(std::memory_order_relaxed);
    const uint64_t metadataLastTick = metadataUnavailable ? 0U : mdNetwork->m_healthLastDataPlaneTick.load(std::memory_order_relaxed);
    const uint64_t metadataTickAge = ageMs(metadataLastTick);
    const bool metadataPlaneInitializing = !metadataUnavailable && metadataLastTick == 0U;
    const bool metadataPlaneStalled = metadataUnavailable || (!metadataPlaneInitializing && metadataTickAge > loopStallThreshold);
    const bool dataPlaneInitializing = trafficPlaneInitializing || metadataPlaneInitializing;
    const bool dataPlaneStalled = trafficPlaneStalled || metadataPlaneStalled;

    // construct JSON objects representing the status of the traffic, metadata, and overall data planes
    json::object trafficPlane = json::object();
    trafficPlane["status"].set<std::string>(trafficPlaneInitializing ? HEALTH_INIT : (trafficPlaneStalled ? HEALTH_FAILED : HEALTH_HEALTHY));
    trafficPlane["epoch"].set<uint64_t>(trafficEpoch);
    trafficPlane["lastTickAgeMs"].set<uint64_t>(trafficTickAge);

    json::object metadataPlane = json::object();
    metadataPlane["status"].set<std::string>(metadataUnavailable ? HEALTH_UNAVAILABLE : (metadataPlaneInitializing ? HEALTH_INIT : (metadataPlaneStalled ? HEALTH_FAILED : HEALTH_HEALTHY)));
    metadataPlane["epoch"].set<uint64_t>(metadataEpoch);
    metadataPlane["lastTickAgeMs"].set<uint64_t>(metadataTickAge);

    json::object dataPlane = json::object();
    dataPlane["status"].set<std::string>(dataPlaneInitializing ? HEALTH_INIT : (dataPlaneStalled ? HEALTH_FAILED : HEALTH_HEALTHY));
    dataPlane["loopStallThresholdMs"].set<uint64_t>(loopStallThreshold);
    dataPlane["traffic"].set<json::object>(trafficPlane);
    dataPlane["metadata"].set<json::object>(metadataPlane);
    health["dataPlane"].set<json::object>(dataPlane);

    const uint64_t submitted = m_network->m_healthTasksSubmitted.load(std::memory_order_relaxed);
    const uint64_t completed = m_network->m_healthTasksCompleted.load(std::memory_order_relaxed);
    const uint64_t inFlight = submitted >= completed ? submitted - completed : 0U;
    const uint64_t lastTaskProgress = m_network->m_healthLastTaskProgress.load(std::memory_order_relaxed);
    const uint64_t taskProgressAge = inFlight > 0U ? ageMs(lastTaskProgress) : 0U;
    const uint64_t queueStallThreshold = 5000U;
    const bool trafficQueueStalled = inFlight > 0U && taskProgressAge > queueStallThreshold;

    // construct JSON object representing the status of the traffic inbound worker queue
    json::object inboundQueue = json::object();
    inboundQueue["submittedTotal"].set<uint64_t>(submitted);
    inboundQueue["completedTotal"].set<uint64_t>(completed);
    inboundQueue["inFlight"].set<uint64_t>(inFlight);
    inboundQueue["lastProgressAgeMs"].set<uint64_t>(taskProgressAge);
    const uint64_t trafficEnqueueFailures = m_network->m_healthTaskEnqueueFailures.load(std::memory_order_relaxed);
    const bool trafficQueueProgressing = !trafficQueueStalled;
    inboundQueue["enqueueFailures"].set<uint64_t>(trafficEnqueueFailures);
    inboundQueue["progressing"].set<bool>(trafficQueueProgressing);

    const uint64_t metadataSubmitted = metadataUnavailable ? 0U : mdNetwork->m_healthTasksSubmitted.load(std::memory_order_relaxed);
    const uint64_t metadataCompleted = metadataUnavailable ? 0U : mdNetwork->m_healthTasksCompleted.load(std::memory_order_relaxed);
    const uint64_t metadataInFlight = metadataSubmitted >= metadataCompleted ? metadataSubmitted - metadataCompleted : 0U;
    const uint64_t metadataLastTaskProgress = metadataUnavailable ? 0U : mdNetwork->m_healthLastTaskProgress.load(std::memory_order_relaxed);
    const uint64_t metadataTaskProgressAge = metadataInFlight > 0U ? ageMs(metadataLastTaskProgress) : 0U;
    const bool metadataQueueStalled = !metadataUnavailable && metadataInFlight > 0U && metadataTaskProgressAge > queueStallThreshold;
    const bool queueStalled = trafficQueueStalled || metadataQueueStalled;

    // construct JSON object representing the status of the metadata inbound worker queue
    json::object metadataQueue = json::object();
    metadataQueue["submittedTotal"].set<uint64_t>(metadataSubmitted);
    metadataQueue["completedTotal"].set<uint64_t>(metadataCompleted);
    metadataQueue["inFlight"].set<uint64_t>(metadataInFlight);
    metadataQueue["lastProgressAgeMs"].set<uint64_t>(metadataTaskProgressAge);
    const uint64_t metadataEnqueueFailures = metadataUnavailable ? 0U : mdNetwork->m_healthTaskEnqueueFailures.load(std::memory_order_relaxed);
    const bool metadataQueueProgressing = !metadataQueueStalled && !metadataUnavailable;
    metadataQueue["enqueueFailures"].set<uint64_t>(metadataEnqueueFailures);
    metadataQueue["progressing"].set<bool>(metadataQueueProgressing);

    // construct JSON object representing the status of all inbound worker queues
    json::object queues = json::object();
    queues["status"].set<std::string>(queueStalled ? HEALTH_FAILED : HEALTH_HEALTHY);
    queues["stallThresholdMs"].set<uint64_t>(queueStallThreshold);
    queues["trafficInboundWorkerQueue"].set<json::object>(inboundQueue);
    queues["metadataInboundWorkerQueue"].set<json::object>(metadataQueue);
    health["queues"].set<json::object>(queues);

    // construct JSON array representing the status of upstream peer networks
    json::array upstreams = json::array();
    uint32_t configuredUpstreams = 0U;
    uint32_t connectedUpstreams = 0U;
    for (const auto& entry : m_host->m_peerNetworks) {
        network::PeerNetwork* upstream = entry.second;
        if (upstream == nullptr)
            continue;

        json::object obj = json::object();
        const bool enabled = upstream->isEnabled();
        const bool connected = upstream->getStatus() == NET_STAT_RUNNING;
        if (enabled)
            configuredUpstreams++;
        if (enabled && connected)
            connectedUpstreams++;

        obj["peerId"].set<uint32_t>(entry.first);
        const uint32_t remotePeerId = upstream->getRemotePeerId();
        obj["remotePeerId"].set<uint32_t>(remotePeerId);
        obj["enabled"].set<bool>(enabled);
        obj["connected"].set<bool>(connected);
        upstreams.push_back(json::value(obj));
    }

    // construct JSON array representing the status of child peer connections
    json::array children = json::array();
    uint32_t connectedPeers = 0U;
    uint32_t connectedChildren = 0U;
    bool metadataDegraded = false;
    for (const auto& entry : m_network->peersSnapshot()) {
        TrafficNetwork::PeerConnectionPtr peer = entry.second;
        if (peer == nullptr)
            continue;
        if (peer->connected())
            connectedPeers++;
        if (peer->peerClass() != PEER_CONN_CLASS_NEIGHBOR)
            continue;

        if (peer->connected())
            connectedChildren++;
        if (peer->missedMetadataUpdates() > 0U)
            metadataDegraded = true;

        json::object obj = json::object();
        obj["peerId"].set<uint32_t>(entry.first);
        obj["identity"].set<std::string>(peer->identity());
        const bool peerConnected = peer->connected();
        const uint64_t lastPingAge = ageMs(peer->lastPing());
        const uint32_t pingsReceived = peer->pingsReceived();
        const uint32_t missedMetadataUpdates = peer->missedMetadataUpdates();
        obj["connected"].set<bool>(peerConnected);
        obj["lastPingAgeMs"].set<uint64_t>(lastPingAge);
        obj["pingsReceived"].set<uint32_t>(pingsReceived);
        obj["missedMetadataUpdates"].set<uint32_t>(missedMetadataUpdates);
        children.push_back(json::value(obj));
    }

    // construct JSON object representing the connectivity status of the network
    const bool partitioned = configuredUpstreams > 0U && connectedUpstreams == 0U;
    const bool upstreamDegraded = configuredUpstreams > connectedUpstreams && connectedUpstreams > 0U;
    json::object connectivity = json::object();
    connectivity["status"].set<std::string>(partitioned ? HEALTH_PARTITIONED : ((upstreamDegraded || metadataDegraded) ? HEALTH_DEGRADED : HEALTH_HEALTHY));
    connectivity["configuredUpstreams"].set<uint32_t>(configuredUpstreams);
    connectivity["connectedUpstreams"].set<uint32_t>(connectedUpstreams);
    connectivity["connectedPeers"].set<uint32_t>(connectedPeers);
    connectivity["connectedChildren"].set<uint32_t>(connectedChildren);
    connectivity["upstreams"].set<json::array>(upstreams);
    connectivity["children"].set<json::array>(children);
    health["connectivity"].set<json::object>(connectivity);

    // construct JSON object representing the status of network traffic
    const uint64_t lastPacket = m_network->m_healthLastPacketReceived.load(std::memory_order_relaxed);
    const uint64_t lastProtocolPacket = m_network->m_healthLastProtocolPacketReceived.load(std::memory_order_relaxed);
    const uint64_t trafficIdleThreshold = 60000U;
    const bool trafficSeen = lastProtocolPacket != 0U;
    const bool trafficIdle = !trafficSeen || ageMs(lastProtocolPacket) > trafficIdleThreshold;
    json::object traffic = json::object();
    traffic["status"].set<std::string>(trafficIdle ? HEALTH_IDLE : HEALTH_HEALTHY);
    const uint64_t packetsReceived = m_network->m_healthPacketsReceived.load(std::memory_order_relaxed);
    const uint64_t protocolPacketsReceived = m_network->m_healthProtocolPacketsReceived.load(std::memory_order_relaxed);
    const uint64_t lastPacketAge = ageMs(lastPacket);
    const uint64_t lastProtocolPacketAge = ageMs(lastProtocolPacket);
    const uint64_t metadataPacketsReceived = metadataUnavailable ? 0U : mdNetwork->m_healthPacketsReceived.load(std::memory_order_relaxed);
    const uint64_t lastMetadataPacketAge = metadataUnavailable ? 0U : ageMs(mdNetwork->m_healthLastPacketReceived.load(std::memory_order_relaxed));
    const int32_t activeCalls = network::TrafficNetwork::MetricsLogging::getTotalActiveCalls();
    traffic["packetsReceived"].set<uint64_t>(packetsReceived);
    traffic["protocolPacketsReceived"].set<uint64_t>(protocolPacketsReceived);
    traffic["lastPacketAgeMs"].set<uint64_t>(lastPacketAge);
    traffic["lastProtocolPacketAgeMs"].set<uint64_t>(lastProtocolPacketAge);
    traffic["metadataPacketsReceived"].set<uint64_t>(metadataPacketsReceived);
    traffic["lastMetadataPacketAgeMs"].set<uint64_t>(lastMetadataPacketAge);
    traffic["idleThresholdMs"].set<uint64_t>(trafficIdleThreshold);
    traffic["activeCalls"].set<int32_t>(activeCalls);
    health["traffic"].set<json::object>(traffic);

    // determine the overall health status of the network based on individual components
    std::string overall = HEALTH_HEALTHY;
    if (dataPlaneInitializing) {
        overall = HEALTH_INIT;
    }

    if (trafficIdle && overall == HEALTH_HEALTHY) {
        overall = HEALTH_IDLE;
    }

    if (upstreamDegraded || metadataDegraded) {
        overall = HEALTH_DEGRADED;
    }

    if (partitioned) {
        overall = HEALTH_PARTITIONED;
        reasonCodes.push_back(json::value(HEALTH_REASON_ALL_UPSTREAMS_DISCONNECTED));
        reasons.push_back(json::value("all configured upstream FNE connections are disconnected"));
    }

    if (dataPlaneStalled || queueStalled) {
        overall = HEALTH_FAILED;
    }

    if (trafficPlaneStalled) {
        reasonCodes.push_back(json::value(HEALTH_REASON_TRAFFIC_DATA_PLANE_STALLED));
        reasons.push_back(json::value("traffic processing loop is not progressing"));
    }

    if (metadataPlaneStalled) {
        reasonCodes.push_back(json::value(metadataUnavailable ? HEALTH_REASON_METADATA_NETWORK_UNAVAILABLE : HEALTH_REASON_METADATA_DATA_PLANE_STALLED));
        reasons.push_back(json::value(metadataUnavailable ? "metadata network is not initialized" : "metadata processing loop is not progressing"));
    }

    if (trafficQueueStalled) {
        reasonCodes.push_back(json::value(HEALTH_REASON_TRAFFIC_INBOUND_QUEUE_STALLED));
        reasons.push_back(json::value("traffic inbound worker queue contains stale work"));
    }

    if (metadataQueueStalled) {
        reasonCodes.push_back(json::value(HEALTH_REASON_METADATA_INBOUND_QUEUE_STALLED));
        reasons.push_back(json::value("metadata inbound worker queue contains stale work"));
    }

    if (upstreamDegraded) {
        reasonCodes.push_back(json::value(HEALTH_REASON_UPSTREAM_CONNECTIVITY_DEGRADED));
        reasons.push_back(json::value("one or more configured upstream FNE connections are disconnected"));
    }

    if (metadataDegraded) {
        reasonCodes.push_back(json::value(HEALTH_REASON_METADATA_UPDATES_MISSED));
        reasons.push_back(json::value("one or more child FNEs have missed metadata updates"));
    }

    uint32_t ridTotalEntries = m_network->m_ridLookup->table().size();
    if (ridTotalEntries == 0U) {
        overall = HEALTH_DEGRADED;
        reasonCodes.push_back(json::value(HEALTH_REASON_NO_RIDS_DEFINED));
        reasons.push_back(json::value("no radio IDs are defined"));
    }

    uint32_t tgTotalEntries = m_network->m_tidLookup->groupVoice().size();
    if (tgTotalEntries == 0U) {
        overall = HEALTH_DEGRADED;
        reasonCodes.push_back(json::value(HEALTH_REASON_NO_TGIDS_DEFINES));
        reasons.push_back(json::value("no talkgroup IDs are defined"));
    }

    uint32_t peerListTotalEntries = m_peerListLookup->table().size();
    if (peerListTotalEntries == 0U) {
        overall = HEALTH_DEGRADED;
        reasonCodes.push_back(json::value(HEALTH_REASON_NO_PEERS_DEFINED));
        reasons.push_back(json::value("no peers are defined"));
    }

    health["overall"].set<std::string>(overall);
    health["reasonCodes"].set<json::array>(reasonCodes);
    health["reasons"].set<json::array>(reasons);
    response["health"].set<json::object>(health);
    reply.payload(response);
}

/* REST API endpoint; implements get reset total calls request. */

void RESTAPI::restAPI_GetResetTotalCalls(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    LogInfoEx(LOG_REST, "request to reset total calls processed");
    if (m_network != nullptr) {
        TrafficNetwork::MetricsLogging::resetCallsProcessed(m_network);
    }

    reply.payload(response);
}

/* REST API endpoint; implements get reset active calls request. */

void RESTAPI::restAPI_GetResetActiveCalls(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    LogInfoEx(LOG_REST, "request to reset total active calls");
    if (m_network != nullptr) {
        TrafficNetwork::MetricsLogging::resetActiveCalls();
    }

    reply.payload(response);
}

/* REST API endpoint; implements get reset call collisions request. */

void RESTAPI::restAPI_GetResetCallCollisions(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    LogInfoEx(LOG_REST, "request to reset total call collisions");
    if (m_network != nullptr) {
        TrafficNetwork::MetricsLogging::resetCallCollisions(m_network);
    }

    reply.payload(response);
}

/* REST API endpoint; implements get reset call switches request. */

void RESTAPI::restAPI_GetResetCallSwitches(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    LogInfoEx(LOG_REST, "request to reset total call switches");
    if (m_network != nullptr) {
        TrafficNetwork::MetricsLogging::resetCallSwitches(m_network);
    }

    reply.payload(response);
}

/* REST API endpoint; implements get unit registration list request. */

void RESTAPI::restAPI_GetUnitRegList(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::array units = json::array();
    if (m_network != nullptr) {
        std::vector<uint32_t> unitRegTable = m_network->m_globalAff->unitRegTable();

        for (auto entry : unitRegTable) {
            uint32_t srcId = entry;
            units.push_back(json::value((double)srcId));
        }

        uint32_t totalUnits = unitRegTable.size();
        response["totalUnits"].set<uint32_t>(totalUnits);
    }

    response["units"].set<json::array>(units);
    reply.payload(response);
}

/* REST API endpoint; implements get affiliation list request. */

void RESTAPI::restAPI_GetAffList(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::array affs = json::array();
    if (m_network != nullptr) {
        uint32_t totalAffiliations = 0U;
        if (m_network->peerCount() > 0U) {
            std::vector<uint32_t> peerIds = std::vector<uint32_t>();

            for (const auto& entry : m_network->peersSnapshot()) {
                uint32_t peerId = entry.first;
                TrafficNetwork::PeerConnectionPtr peer = entry.second;
                if (peer != nullptr) {
                    peerIds.push_back(peerId);
                }
            }

            for (uint32_t peerId : peerIds) {
                std::shared_ptr<fne_lookups::AffiliationLookup> affLookup = m_network->getPeerAffiliations(peerId);
                if (affLookup != nullptr) {
                    std::unordered_map<uint32_t, uint32_t> affTable = affLookup->grpAffTable();

                    json::object peerObj = json::object();
                    peerObj["peerId"].set<uint32_t>(peerId);

                    json::array peerAffs = json::array();
                    if (affLookup->grpAffSize() > 0U) {
                        for (auto entry : affTable) {
                            uint32_t srcId = entry.first;
                            uint32_t dstId = entry.second;

                            json::object affObj = json::object();
                            affObj["srcId"].set<uint32_t>(srcId);
                            affObj["dstId"].set<uint32_t>(dstId);
                            peerAffs.push_back(json::value(affObj));
                        }
                    }

                    peerObj["affiliations"].set<json::array>(peerAffs);
                    affs.push_back(json::value(peerObj));
                    ++totalAffiliations;
                }
            }
        }

        response["totalAffiliations"].set<uint32_t>(totalAffiliations);
    }

    response["affiliations"].set<json::array>(affs);
    reply.payload(response);
}

/* REST API endpoint; implements get talkgroup grant list request. */

void RESTAPI::restAPI_GetGrantList(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::array grants = json::array();
    if (m_network != nullptr) {
        std::unordered_map<uint32_t, uint32_t> grantSrcIdTable = m_network->m_globalAff->grantSrcIdTable();
        std::unordered_map<uint32_t, uint32_t> grantSSRCTable = m_network->m_globalAff->grantSSRCTable();

        for (auto entry : grantSrcIdTable) {
            uint32_t dstId = entry.first;
            uint32_t srcId = entry.second;

            json::object grantObj = json::object();
            grantObj["srcId"].set<uint32_t>(srcId);
            grantObj["dstId"].set<uint32_t>(dstId);

            uint32_t ssrc = 0U;
            grantSSRCTable.find(dstId) != grantSSRCTable.end() ? ssrc = grantSSRCTable[dstId] : ssrc = 0U;
            grantObj["ssrc"].set<uint32_t>(ssrc);

            grants.push_back(json::value(grantObj));
        }

        uint32_t totalGrants = grantSrcIdTable.size();
        response["totalGrants"].set<uint32_t>(totalGrants);
    }

    response["grants"].set<json::array>(grants);
    reply.payload(response);
}

/* REST API endpoint; implements get spanning tree list request. */

void RESTAPI::restAPI_GetSpanningTree(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object response = json::object();
    setResponseDefaultStatus(response);

    json::array tree = json::array();
    if (m_network != nullptr) {
        SpanningTree::serializeTree(m_network->m_treeRoot, tree);
    }

    response["masterTree"].set<json::array>(tree);
    reply.payload(response);
}

/*
** Digital Mobile Radio
*/

/* REST API endpoint; implements DMR RID operations request. */

void RESTAPI::restAPI_PutDMRRID(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    using namespace dmr::defines;
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    // validate state is a string within the JSON blob
    if (!req["command"].is<std::string>()) {
        errorPayload(reply, "command was not valid");
        return;
    }

    // validate destination ID is a integer within the JSON blob
    if (!req["dstId"].is<uint32_t>()) {
        errorPayload(reply, "destination ID was not valid");
        return;
    }

    // validate destination ID is a integer within the JSON blob
    if (!req["slot"].is<uint8_t>()) {
        errorPayload(reply, "slot was not valid");
        return;
    }

    const uint32_t peerId = req["peerId"].getDefault<uint32_t>(0U);
    const uint32_t dstId = req["dstId"].get<uint32_t>();
    const uint8_t slot = req["slot"].get<uint8_t>();

    if (dstId == 0U) {
        errorPayload(reply, "destination ID was not valid");
        return;
    }

    if (slot == 0U || slot >= 3U) {
        errorPayload(reply, "invalid DMR slot number (slot == 0 or slot > 3)");
        return;
    }

    const std::string command = req["command"].get<std::string>();
    if (::strtolower(command) == RID_CMD_PAGE) {
        errorPayload(reply, "OK", HTTPPayload::OK);
        m_network->m_tagDMR->write_Call_Alrt(peerId, slot, WUID_ALL, dstId);
    }
    else if (::strtolower(command) == RID_CMD_CHECK) {
        // determine the peer ID to use for this operation, either the provided peer ID or the one registered for the destination ID
        const uint32_t operationPeerId = peerId != 0U ? peerId : m_network->findPeerUnitReg(dstId);
        const uint64_t operationId = m_network->subscriberOperations().start(SubscriberOperationStore::Protocol::DMR,
            SubscriberOperationStore::Kind::RADIO_CHECK, dstId, operationPeerId);
        if (operationId == 0U) {
            errorPayload(reply, "an equivalent radio check is already pending");
            return;
        }

        // send the radio check command to the network layer
        m_network->m_tagDMR->write_Ext_Func(operationPeerId, slot, ExtendedFunctions::CHECK, WUID_ALL, dstId);
        json::object response = json::object();
        setResponseDefaultStatus(response);
        response["operationId"].set<uint64_t>(operationId);
        response["state"].set<std::string>("pending");
        reply.payload(response);
    }
    else if (::strtolower(command) == RID_CMD_INHIBIT) {
        // determine the peer ID to use for this operation, either the provided peer ID or the one registered for the destination ID
        const uint32_t operationPeerId = peerId != 0U ? peerId : m_network->findPeerUnitReg(dstId);
        const uint64_t operationId = m_network->subscriberOperations().start(SubscriberOperationStore::Protocol::DMR,
            SubscriberOperationStore::Kind::INHIBIT, dstId, operationPeerId);
        if (operationId == 0U) {
            errorPayload(reply, "an equivalent inhibit operation is already pending");
            return;
        }

        // send the inhibit command to the network layer
        m_network->m_tagDMR->write_Ext_Func(operationPeerId, slot, ExtendedFunctions::INHIBIT, WUID_STUNI, dstId);
        json::object response = json::object();
        setResponseDefaultStatus(response);
        response["operationId"].set<uint64_t>(operationId);
        response["state"].set<std::string>("pending");
        reply.payload(response);
    }
    else if (::strtolower(command) == RID_CMD_UNINHIBIT) {
        // determine the peer ID to use for this operation, either the provided peer ID or the one registered for the destination ID
        const uint32_t operationPeerId = peerId != 0U ? peerId : m_network->findPeerUnitReg(dstId);
        const uint64_t operationId = m_network->subscriberOperations().start(SubscriberOperationStore::Protocol::DMR,
            SubscriberOperationStore::Kind::UNINHIBIT, dstId, operationPeerId);
        if (operationId == 0U) {
            errorPayload(reply, "an equivalent uninhibit operation is already pending");
            return;
        }

        // send the uninhibit command to the network layer
        m_network->m_tagDMR->write_Ext_Func(operationPeerId, slot, ExtendedFunctions::UNINHIBIT, WUID_STUNI, dstId);
        json::object response = json::object();
        setResponseDefaultStatus(response);
        response["operationId"].set<uint64_t>(operationId);
        response["state"].set<std::string>("pending");
        reply.payload(response);
    }
    else {
        errorPayload(reply, "invalid command");
        return;
    }
}

/*
** Project 25
*/

/* REST API endpoint; implements P25 RID operation request. */

void RESTAPI::restAPI_PutP25RID(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    using namespace p25::defines;
    if (!validateAuth(request, reply)) {
        return;
    }

    json::object req = json::object();
    if (!parseRequestBody(request, reply, req)) {
        return;
    }

    // validate state is a string within the JSON blob
    if (!req["command"].is<std::string>()) {
        errorPayload(reply, "command was not valid");
        return;
    }

    // validate destination ID is a integer within the JSON blob
    if (!req["dstId"].is<uint32_t>()) {
        errorPayload(reply, "destination ID was not valid");
        return;
    }

    const uint32_t peerId = req["peerId"].getDefault<uint32_t>(0U);
    const uint32_t dstId = req["dstId"].get<uint32_t>();

    if (dstId == 0U) {
        errorPayload(reply, "destination ID was not valid");
        return;
    }

    const std::string command = req["command"].get<std::string>();

    if (::strtolower(command) == RID_CMD_PAGE) {
        errorPayload(reply, "OK", HTTPPayload::OK);
        m_network->m_tagP25->write_TSDU_Call_Alrt(peerId, WUID_FNE, dstId);
    }
    else if (::strtolower(command) == RID_CMD_CHECK) {
        // determine the peer ID to use for this operation, either the provided peer ID or the one registered for the destination ID
        const uint32_t operationPeerId = peerId != 0U ? peerId : m_network->findPeerUnitReg(dstId);
        const uint64_t operationId = m_network->subscriberOperations().start(SubscriberOperationStore::Protocol::P25,
            SubscriberOperationStore::Kind::RADIO_CHECK, dstId, operationPeerId);

        // if the operation ID is 0, it means an equivalent operation is already pending
        if (operationId == 0U) {
            errorPayload(reply, "an equivalent radio check is already pending");
            return;
        }

        // send the radio check command to the network layer
        m_network->m_tagP25->write_TSDU_Ext_Func(operationPeerId, ExtendedFunctions::CHECK, WUID_FNE, dstId);
        json::object response = json::object();
        setResponseDefaultStatus(response);
        response["operationId"].set<uint64_t>(operationId);
        response["state"].set<std::string>("pending");
        reply.payload(response);
    }
    else if (::strtolower(command) == RID_CMD_STATUS_QUERY) {
        // determine the peer ID to use for this operation, either the provided peer ID or the one registered for the destination ID
        const uint32_t operationPeerId = peerId != 0U ? peerId : m_network->findPeerUnitReg(dstId);
        const uint64_t operationId = m_network->subscriberOperations().start(SubscriberOperationStore::Protocol::P25,
            SubscriberOperationStore::Kind::STATUS_QUERY, dstId, operationPeerId);

        // if the operation ID is 0, it means an equivalent operation is already pending
        if (operationId == 0U) {
            errorPayload(reply, "an equivalent status query is already pending");
            return;
        }

        // send the status query command to the network layer
        m_network->m_tagP25->write_TSDU_Status_Query(operationPeerId, dstId);
        json::object response = json::object();
        setResponseDefaultStatus(response);
        response["operationId"].set<uint64_t>(operationId);
        response["state"].set<std::string>("pending");
        reply.payload(response);
    }
    else if (::strtolower(command) == RID_CMD_MESSAGE_UPDATE) {
        if (!req["message"].is<uint16_t>()) {
            errorPayload(reply, "message was not valid");
            return;
        }

        // determine the peer ID to use for this operation, either the provided peer ID or the one registered for the destination ID
        const uint16_t message = req["message"].get<uint16_t>();
        const uint32_t operationPeerId = peerId != 0U ? peerId : m_network->findPeerUnitReg(dstId);
        if (operationPeerId == 0U) {
            errorPayload(reply, "message update requires a known subscriber route or explicit peerId");
            return;
        }

        const uint64_t operationId = m_network->subscriberOperations().start(SubscriberOperationStore::Protocol::P25,
            SubscriberOperationStore::Kind::MESSAGE_UPDATE, dstId, operationPeerId, message);

        // if the operation ID is 0, it means an equivalent operation is already pending
        if (operationId == 0U) {
            errorPayload(reply, "an equivalent message update is already pending");
            return;
        }

        // send the message update command to the network layer
        m_network->m_tagP25->write_TSDU_Message_Update(operationPeerId, dstId, message);
        json::object response = json::object();
        setResponseDefaultStatus(response);
        response["operationId"].set<uint64_t>(operationId);
        response["state"].set<std::string>("pending");
        reply.payload(response);
    }
    else if (::strtolower(command) == RID_CMD_INHIBIT) {
        // determine the peer ID to use for this operation, either the provided peer ID or the one registered for the destination ID
        const uint32_t operationPeerId = peerId != 0U ? peerId : m_network->findPeerUnitReg(dstId);
        const uint64_t operationId = m_network->subscriberOperations().start(SubscriberOperationStore::Protocol::P25,
            SubscriberOperationStore::Kind::INHIBIT, dstId, operationPeerId);

        // if the operation ID is 0, it means an equivalent operation is already pending
        if (operationId == 0U) {
            errorPayload(reply, "an equivalent inhibit is already pending");
            return;
        }

        // send the inhibit command to the network layer
        m_network->m_tagP25->write_TSDU_Ext_Func(operationPeerId, ExtendedFunctions::INHIBIT, WUID_FNE, dstId);
        json::object response = json::object();
        setResponseDefaultStatus(response);
        response["operationId"].set<uint64_t>(operationId);
        response["state"].set<std::string>("pending");
        reply.payload(response);
    }
    else if (::strtolower(command) == RID_CMD_UNINHIBIT) {
        // determine the peer ID to use for this operation, either the provided peer ID or the one registered for the destination ID
        const uint32_t operationPeerId = peerId != 0U ? peerId : m_network->findPeerUnitReg(dstId);
        const uint64_t operationId = m_network->subscriberOperations().start(SubscriberOperationStore::Protocol::P25,
            SubscriberOperationStore::Kind::UNINHIBIT, dstId, operationPeerId);

        // if the operation ID is 0, it means an equivalent operation is already pending
        if (operationId == 0U) {
            errorPayload(reply, "an equivalent uninhibit is already pending");
            return;
        }

        // send the uninhibit command to the network layer
        m_network->m_tagP25->write_TSDU_Ext_Func(operationPeerId, ExtendedFunctions::UNINHIBIT, WUID_FNE, dstId);
        json::object response = json::object();
        setResponseDefaultStatus(response);
        response["operationId"].set<uint64_t>(operationId);
        response["state"].set<std::string>("pending");
        reply.payload(response);
    }
    else if (::strtolower(command) == RID_CMD_DYN_REGRP) {
        // validate source ID is a integer within the JSON blob
        if (!req["tgId"].is<uint32_t>()) {
            errorPayload(reply, "talkgroup ID was not valid");
            return;
        }

        const uint32_t tgId = req["tgId"].get<uint32_t>();

        errorPayload(reply, "OK", HTTPPayload::OK);
        m_network->m_tagP25->write_TSDU_Ext_Func(peerId, ExtendedFunctions::DYN_REGRP_REQ, tgId, dstId);
    }
    else if (::strtolower(command) == RID_CMD_DYN_REGRP_CANCEL) {
        errorPayload(reply, "OK", HTTPPayload::OK);
        m_network->m_tagP25->write_TSDU_Ext_Func(peerId, ExtendedFunctions::DYN_REGRP_CANCEL, 0U, dstId);
    }
    else if (::strtolower(command) == RID_CMD_DYN_REGRP_LOCK) {
        errorPayload(reply, "OK", HTTPPayload::OK);
        m_network->m_tagP25->write_TSDU_Ext_Func(peerId, ExtendedFunctions::DYN_REGRP_LOCK, 0U, dstId);
    }
    else if (::strtolower(command) == RID_CMD_DYN_REGRP_UNLOCK) {
        errorPayload(reply, "OK", HTTPPayload::OK);
        m_network->m_tagP25->write_TSDU_Ext_Func(peerId, ExtendedFunctions::DYN_REGRP_UNLOCK, 0U, dstId);
    }
    else if (::strtolower(command) == RID_CMD_GAQ) {
        errorPayload(reply, "OK", HTTPPayload::OK);
        m_network->m_tagP25->write_TSDU_Grp_Aff_Q(peerId, dstId);
    }
    else if (::strtolower(command) == RID_CMD_UREG) {
        errorPayload(reply, "OK", HTTPPayload::OK);
        m_network->m_tagP25->write_TSDU_U_Reg_Cmd(peerId, dstId);
    }
    else {
        errorPayload(reply, "invalid command");
        return;
    }
}

/* REST API endpoint; retrieves a subscriber operation. */

void RESTAPI::restAPI_GetRIDOperation(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    // retrieve the operation ID from the request URL and fetch the corresponding operation from the store
    const uint64_t operationId = ::strtoull(match[1U].str().c_str(), nullptr, 10);
    SubscriberOperationStore::Operation operation;
    if (operationId == 0U || !m_network->subscriberOperations().get(operationId, operation)) {
        errorPayload(reply, "operation was not found", HTTPPayload::NOT_FOUND);
        return;
    }

    // construct the JSON response with the operation details
    json::object response = json::object();
    setResponseDefaultStatus(response);
    response["operationId"].set<uint64_t>(operation.id);
    response["protocol"].set<std::string>(SubscriberOperationStore::protocolName(operation.protocol));
    response["operation"].set<std::string>(SubscriberOperationStore::kindName(operation.kind));
    response["state"].set<std::string>(SubscriberOperationStore::stateName(operation.state));
    response["targetId"].set<uint32_t>(operation.targetId);
    response["peerId"].set<uint32_t>(operation.peerId);
    response["requestValue"].set<uint32_t>(operation.requestValue);
    response["resultValue"].set<uint32_t>(operation.resultValue);
    response["createdAt"].set<uint64_t>(operation.createdAt);
    response["completedAt"].set<uint64_t>(operation.completedAt);

    reply.payload(response);
}

/* REST API endpoint; retrieves recent subscriber operations. */

void RESTAPI::restAPI_GetRIDOperationHistory(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    // retrieve the requested count of recent operations from the URL and limit it to 64 if necessary
    const uint64_t requestedCount = ::strtoull(match[1U].str().c_str(), nullptr, 10);
    const uint32_t count = requestedCount > 64U ? 64U : static_cast<uint32_t>(requestedCount);
    const std::vector<SubscriberOperationStore::Operation> operations = m_network->subscriberOperations().getLast(count);

    // construct the JSON array of recent operations
    json::array operationHistory = json::array();
    for (const SubscriberOperationStore::Operation& operation : operations) {
        json::object operationObj = json::object();
        operationObj["operationId"].set<uint64_t>(operation.id);
        operationObj["protocol"].set<std::string>(SubscriberOperationStore::protocolName(operation.protocol));
        operationObj["operation"].set<std::string>(SubscriberOperationStore::kindName(operation.kind));
        operationObj["state"].set<std::string>(SubscriberOperationStore::stateName(operation.state));
        operationObj["targetId"].set<uint32_t>(operation.targetId);
        operationObj["peerId"].set<uint32_t>(operation.peerId);
        operationObj["requestValue"].set<uint32_t>(operation.requestValue);
        operationObj["resultValue"].set<uint32_t>(operation.resultValue);
        operationObj["createdAt"].set<uint64_t>(operation.createdAt);
        operationObj["completedAt"].set<uint64_t>(operation.completedAt);
        operationHistory.push_back(json::value(operationObj));
    }

    // construct the JSON response with the operation history array
    json::object response = json::object();
    setResponseDefaultStatus(response);
    response["operations"].set<json::array>(operationHistory);
    reply.payload(response);
}

/* REST API endpoint; retrieves the latest P25 subscriber status. */

void RESTAPI::restAPI_GetP25RIDStatus(const HTTPPayload& request, HTTPPayload& reply, const RequestMatch& match)
{
    if (!validateAuth(request, reply)) {
        return;
    }

    // retrieve the subscriber ID from the request URL and fetch the corresponding P25 status from the store
    const uint32_t subscriberId = static_cast<uint32_t>(::strtoul(match[1U].str().c_str(), nullptr, 10));
    SubscriberOperationStore::Status status;
    if (subscriberId == 0U || !m_network->subscriberOperations().getP25Status(subscriberId, status)) {
        errorPayload(reply, "subscriber status was not found", HTTPPayload::NOT_FOUND);
        return;
    }

    // construct the JSON response with the P25 subscriber status details
    json::object response = json::object();
    setResponseDefaultStatus(response);
    response["protocol"].set<std::string>("p25");
    response["subscriberId"].set<uint32_t>(status.subscriberId);
    response["peerId"].set<uint32_t>(status.peerId);
    response["statusValue"].set<uint16_t>(status.value);
    response["solicited"].set<bool>(status.solicited);
    response["observedAt"].set<uint64_t>(status.observedAt);
    reply.payload(response);
}

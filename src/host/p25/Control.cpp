// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Modem Host Software
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2016,2017,2018 Jonathan Naylor, G4KLX
 *  Copyright (C) 2017-2026 Bryan Biedenkapp, N2PLL
 *  Copyright (C) 2026 Charles Bricker, K3NOP
 *  Copyright (C) 2026 David Andrzejewski
 *
 */
#include "Defines.h"
#include "common/p25/P25Defines.h"
#include "common/p25/acl/AccessControl.h"
#include "common/p25/P25Utils.h"
#include "common/p25/Sync.h"
#include "common/AESCrypto.h"
#include "common/Log.h"
#include "common/Utils.h"
#include "p25/Control.h"
#include "modem/ModemV24.h"
#include "HostMain.h"
#include "Host.h"

using namespace p25::packet;
using namespace p25::defines;
using namespace p25;

#include <cassert>
#include <cstring>

// ---------------------------------------------------------------------------
//  Constants
// ---------------------------------------------------------------------------

const uint8_t MAX_SYNC_BYTES_ERRS = 4U;
const uint32_t TSBK_PCH_CCH_CNT = 6U;
const uint32_t MAX_PREAMBLE_TDU_CNT = 64U;

const uint32_t VOICE_CALL_TERM_TIMEOUT = 1000U;  // ms

// failsafe for a lost control channel unpermit; twice the CC grant timer so a
// grant refreshed by a repeated SNDCP channel request is never cut short
const uint32_t DATA_CH_PERMIT_HOLD_TIMEOUT = 30U; // s

// ---------------------------------------------------------------------------
//  Static Class Members
// ---------------------------------------------------------------------------

std::mutex Control::s_queueLock;
std::mutex Control::s_activeTGLock;

// ---------------------------------------------------------------------------
//  Public Class Members
// ---------------------------------------------------------------------------

/* Initializes a new instance of the Control class. */

Control::Control(bool authoritative, uint32_t nac, uint32_t callHang, uint32_t queueSize, modem::Modem* modem, network::Network* network,
    uint32_t timeout, uint32_t tgHang, bool duplex, ::lookups::ChannelLookup* chLookup, ::lookups::RadioIdLookup* ridLookup,
    ::lookups::RadioAliasLookup* ridAliasLookup,
    ::lookups::TalkgroupRulesLookup* tidLookup, ::lookups::IdenTableLookup* idenTable, ::lookups::RSSIInterpolator* rssiMapper,
    bool dumpPDUData, bool repeatPDU, bool dumpTSBKData, bool debug, bool verbose) :
    m_voice(nullptr),
    m_data(nullptr),
    m_control(nullptr),
    m_authoritative(authoritative),
    m_nac(nac),
    m_txNAC(nac),
    m_timeout(timeout),
    m_modem(modem),
    m_isModemDFSI(false),
    m_network(network),
    m_ignorePDUCRC(false),
    m_inhibitUnauth(false),
    m_legacyGroupGrnt(true),
    m_legacyGroupReg(false),
    m_duplex(duplex),
    m_enableControl(false),
    m_dedicatedControl(false),
    m_voiceOnControl(false),
    m_controlOnly(false),
    m_ackTSBKRequests(true),
    m_allowRFGrantTGSteering(false),
    m_disableNetworkHDU(false),
    m_hideRemoteGrantLog(false),
    m_allowExplicitSourceId(false),
    m_convNetGrantDemand(false),
    m_sndcpSupport(false),
    m_ignoreAffiliationCheck(false),
    m_demandUnitRegForRefusedAff(true),
    m_dfsiFDX(false),
    m_forceAllowTG0(false),
    m_immediateCallTerm(true),
    m_explicitTDUGrantRelease(true),
    m_disableDenyResponse(false),
    m_defaultNetIdleTalkgroup(0U),
    m_idenTable(idenTable),
    m_ridLookup(ridLookup),
    m_ridAliasLookup(ridAliasLookup),
    m_tidLookup(tidLookup),
    m_affiliations(nullptr),
    m_controlChData(),
    m_idenEntry(),
    m_activeTG(),
    m_txImmQueue(queueSize, "P25 Imm Frame"),
    m_txQueue(queueSize, "P25 Frame"),
    m_rfState(RS_RF_LISTENING),
    m_rfLastDstId(0U),
    m_rfLastSrcId(0U),
    m_netState(RS_NET_IDLE),
    m_netLastDstId(0U),
    m_netLastSrcId(0U),
    m_netRejectedU2UStream(false),
    m_permittedDstId(0U),
    m_permittedSrcId(0U),
    m_permittedU2U(false),
    m_permittedTelInt(false),
    m_tailOnIdle(false),
    m_ccRunning(false),
    m_ccPrevRunning(false),
    m_ccHalted(false),
    m_rfTimeoutTimer(1000U, timeout),
    m_rfTGHang(1000U, tgHang),
    m_rfLossWatchdog(1000U, 0U, 1500U),
    m_netTimeoutTimer(1000U, timeout),
    m_netTGHang(1000U, 2U),
    m_networkWatchdog(1000U, 0U, 1500U),
    m_adjSiteUpdate(1000U, 75U),
    m_activeTGUpdate(1000U, 5U),
    m_ccPacketInterval(1000U, 0U, 15U),
    m_dataChKeepAlive(1000U, 0U, 15U),
    m_dataChPermitHold(1000U, DATA_CH_PERMIT_HOLD_TIMEOUT),
    m_rfVoiceCallTermTimeout(1000U, VOICE_CALL_TERM_TIMEOUT),
    m_interval(),
    m_hangCount(3U * 8U),
    m_tduPreambleCount(8U),
    m_frameLossCnt(0U),
    m_frameLossThreshold(DEFAULT_FRAME_LOSS_THRESHOLD),
    m_ccFrameCnt(0U),
    m_ccSeq(0U),
    m_random(),
    m_llaRID(),
    m_nid(nac),
    m_siteData(),
    m_rssiMapper(rssiMapper),
    m_rssi(0U),
    m_maxRSSI(0U),
    m_minRSSI(0U),
    m_aveRSSI(0U),
    m_rssiCount(0U),
    m_rfTimeout(false),
    m_netTimeout(false),
    m_ccNotifyActiveTG(false),
    m_disableAdjSiteBroadcast(false),
    m_notifyCC(true),
    m_ignorePktAdmission(false),
    m_ccDebug(debug),
    m_verbose(verbose),
    m_debug(debug)
{
    assert(chLookup != nullptr);
    assert(ridLookup != nullptr);
    assert(tidLookup != nullptr);
    assert(idenTable != nullptr);
    assert(rssiMapper != nullptr);

    m_affiliations = new lookups::P25AffiliationLookup(this, chLookup, verbose);

    // bryanb: this is a hacky check to see if the modem is a ModemV24 or not...
    modem::ModemV24* modemV24 = dynamic_cast<modem::ModemV24*>(modem);
    if (modemV24 != nullptr)
        m_isModemDFSI = true;

    m_interval.start();

    acl::AccessControl::init(m_ridLookup, m_tidLookup);
    if (m_network != nullptr) {
        m_network->setP25RxPacketPreprocessor([this](const uint8_t* data, uint32_t length, uint32_t streamId, uint32_t rxStreamId) {
            if (m_ignorePktAdmission)
                return network::Network::RX_PACKET_PREPROCESS_RESULT::ACCEPT;

            if (data == nullptr || length <= 22U)
                return network::Network::RX_PACKET_PREPROCESS_RESULT::DROP;

            // allow packets on a dedicated control channel to bypass destination filtering
            if (m_dedicatedControl)
                return network::Network::RX_PACKET_PREPROCESS_RESULT::ACCEPT;

            // allow packets matching the currently locked receive stream to bypass destination filtering
            if (rxStreamId != 0U && streamId == rxStreamId)
                return network::Network::RX_PACKET_PREPROCESS_RESULT::ACCEPT;

            const DUID::E duid = (DUID::E)data[22U];
            if (duid == DUID::TDU || duid == DUID::TDULC)
                return network::Network::RX_PACKET_PREPROCESS_RESULT::ACCEPT;

            // PDU messages pack SAP and PDU length into the header space used by the
            // srcId/dstId/LCO fields below (see BaseNetwork::createP25_PDUMessage()), so
            // they cannot be admitted on those fields; pass them to the data handler
            if (duid == DUID::PDU)
                return network::Network::RX_PACKET_PREPROCESS_RESULT::ACCEPT;

            const uint32_t srcId = GET_UINT24(data, 5U);
            const uint32_t dstId = GET_UINT24(data, 8U);

            //LogDebug(LOG_NET, "P25 packet, srcId = %u, dstId = %u, streamId = %u, rxStreamId = %u", srcId, dstId, streamId, rxStreamId);

            // reject packets when no destination is permitted for non-authoritative hosts
            if (!m_authoritative && m_permittedDstId == 0U) {
                if (m_debug)
                    LogDebug(LOG_NET, "[NON-AUTHORITATIVE] P25 packet denial, no permitted destination");
                return network::Network::RX_PACKET_PREPROCESS_RESULT::DROP;
            }

            // enforce the permitted destination for non-authoritative hosts
            if (!m_authoritative && m_permittedDstId != 0U && dstId != m_permittedDstId) {
                if (m_debug)
                    LogDebug(LOG_NET, "[NON-AUTHORITATIVE] P25 packet denial, destination rejection, dstId = %u, permittedDstId = %u",
                        dstId, m_permittedDstId);
                return network::Network::RX_PACKET_PREPROCESS_RESULT::DROP;
            }

            // enforce source ID access control
            if (!acl::AccessControl::validateSrcId(srcId)) {
                if (m_debug)
                    LogDebug(LOG_NET, "P25 packet denial, RID rejection, srcId = %u", srcId);
                return network::Network::RX_PACKET_PREPROCESS_RESULT::DROP;
            }

            // enforce talkgroup or source ID access control
            if (data[4U] == LCO::GROUP) {
                if (!acl::AccessControl::validateTGId(dstId) || !acl::AccessControl::validateTGAccess(srcId, dstId)) {
                    if (m_debug)
                        LogDebug(LOG_NET, "P25 packet denial, TGID/RID admission rejection, srcId = %u, dstId = %u",
                            srcId, dstId);
                    return network::Network::RX_PACKET_PREPROCESS_RESULT::DROP;
                }
            }
            else if (!acl::AccessControl::validateSrcId(dstId)) {
                if (m_debug)
                    LogDebug(LOG_NET, "P25 packet denial, RID rejection, dstId = %u", dstId);
                return network::Network::RX_PACKET_PREPROCESS_RESULT::DROP;
            }

            return network::Network::RX_PACKET_PREPROCESS_RESULT::ACCEPT;
        });
    }

    m_hangCount = callHang * 4U;

    m_voice = new Voice(this, debug, verbose);
    m_control = new ControlSignaling(this, dumpTSBKData, debug, verbose);
    m_data = new Data(this, dumpPDUData, repeatPDU, debug, verbose);

    std::random_device rd;
    std::mt19937 mt(rd());
    m_random = mt;

    // register RPC handlers
    g_RPC->registerHandler(RPC_PERMIT_P25_TG, RPC_FUNC_BIND(Control::RPC_permittedTG, this));
    g_RPC->registerHandler(RPC_ACTIVE_P25_TG, RPC_FUNC_BIND(Control::RPC_activeTG, this));
    g_RPC->registerHandler(RPC_CLEAR_ACTIVE_P25_TG, RPC_FUNC_BIND(Control::RPC_clearActiveTG, this));
    g_RPC->registerHandler(RPC_RELEASE_P25_TG, RPC_FUNC_BIND(Control::RPC_releaseGrantTG, this));
    g_RPC->registerHandler(RPC_TOUCH_P25_TG, RPC_FUNC_BIND(Control::RPC_touchGrantTG, this));
}

/* Finalizes a instance of the Control class. */

Control::~Control()
{
    if (m_network != nullptr)
        m_network->setP25RxPacketPreprocessor({});

    if (m_affiliations != nullptr) {
        delete m_affiliations;
    }

    if (m_voice != nullptr) {
        delete m_voice;
    }

    if (m_control != nullptr) {
        delete m_control;
    }

    if (m_data != nullptr) {
        delete m_data;
    }
}

/* Resets the data states for the RF interface. */

void Control::reset()
{
    m_rfState = RS_RF_LISTENING;
    m_ccHalted = false;

    if (m_voice != nullptr) {
        m_voice->resetRF();
    }

    if (m_data != nullptr) {
        m_data->resetRF();
    }

    if (m_control != nullptr) {
        m_control->resetU2UAvailabilityTransactions();
        m_control->resetGroupAffQueryTransactions();
    }

    m_txImmQueue.clear();
    m_txQueue.clear();
}

/* Helper to set P25 configuration options. */

void Control::setOptions(yaml::Node& conf, const std::string cwCallsign, const ::lookups::VoiceChData controlChData,
    uint32_t netId, uint32_t sysId, uint8_t rfssId, uint8_t siteId, uint8_t channelId, uint32_t channelNo, bool printOptions)
{
    yaml::Node systemConf = conf["system"];
    yaml::Node p25Protocol = conf["protocols"]["p25"];

    if (m_isModemDFSI) {
        yaml::Node modemConf = systemConf["modem"];
        yaml::Node dfsiConf = modemConf["dfsi"];
        m_dfsiFDX = dfsiConf["fullDuplex"].as<bool>(false);
    }

    m_tduPreambleCount = p25Protocol["tduPreambleCount"].as<uint32_t>(8U);

    yaml::Node rfssConfig = systemConf["config"];
    m_control->m_patchSuperGroup = (uint32_t)::strtoul(rfssConfig["pSuperGroup"].as<std::string>("FFFE").c_str(), NULL, 16);
    m_control->m_announcementGroup = (uint32_t)::strtoul(rfssConfig["announcementGroup"].as<std::string>("FFFE").c_str(), NULL, 16);
    m_defaultNetIdleTalkgroup = (uint32_t)rfssConfig["defaultNetIdleTalkgroup"].as<uint32_t>(0U);

    m_ignorePDUCRC = p25Protocol["ignoreDataCRC"].as<bool>(false);

    m_inhibitUnauth = p25Protocol["inhibitUnauthorized"].as<bool>(false);
    m_legacyGroupGrnt = p25Protocol["legacyGroupGrnt"].as<bool>(true);
    m_legacyGroupReg = p25Protocol["legacyGroupReg"].as<bool>(false);

    m_control->m_verifyAff = p25Protocol["verifyAff"].as<bool>(false);
    m_control->m_verifyReg = p25Protocol["verifyReg"].as<bool>(false);

    m_control->m_requireLLAForReg = p25Protocol["requireLLAForReg"].as<bool>(false);

    if (m_control->m_requireLLAForReg) {
        if (m_network != nullptr) {
            m_network->setKEKKeyResponseCallback([=](uint32_t srcId, p25::kmm::KeyItem ki, uint8_t algId, uint8_t keyLength) {
                (void)algId;
                processLLAResponse(srcId, &ki, keyLength);
            });
        }

        if (m_network == nullptr) {
            m_control->m_requireLLAForReg = false;
        }
    }

    m_control->m_noStatusAck = p25Protocol["noStatusAck"].as<bool>(false);
    m_control->m_noMessageAck = p25Protocol["noMessageAck"].as<bool>(true);
    m_control->m_unitToUnitAvailCheck = p25Protocol["unitToUnitAvailCheck"].as<bool>(true);
    m_control->m_telephoneInterconnect = p25Protocol["telephoneInterconnect"].as<bool>(false);

    m_sndcpSupport = p25Protocol["sndcpSupport"].as<bool>(false);

    m_ignoreAffiliationCheck = p25Protocol["ignoreAffiliationCheck"].as<bool>(false);
    m_demandUnitRegForRefusedAff = p25Protocol["demandUnitRegForRefusedAff"].as<bool>(true);

    yaml::Node control = p25Protocol["control"];
    m_enableControl = control["enable"].as<bool>(false);
    if (m_enableControl) {
        m_dedicatedControl = control["dedicated"].as<bool>(false);
        m_convNetGrantDemand = false;
    }
    else {
        m_dedicatedControl = false;
    }

    m_voiceOnControl = control["voiceOnControl"].as<bool>(false);

    if (m_voiceOnControl) {
        LogWarning(LOG_P25, "HERE BE DRAGONS! Voice on Control is an unsupported/undocumented configuration; are you sure you should be doing this?");
    }

    // if control channel is off for voice on control off
    if (!m_enableControl) {
        m_voiceOnControl = false;
    }

    m_controlOnly = p25Protocol["controlOnly"].as<bool>(false);

    // if we're a dedicated control channel don't set the control only flag
    if (m_dedicatedControl) {
        m_controlOnly = false;
    }

    m_ackTSBKRequests = control["ackRequests"].as<bool>(true);
    m_allowRFGrantTGSteering = control["allowRFGrantTGSteering"].as<bool>(false);
    if (m_allowRFGrantTGSteering && (!m_enableControl || m_dedicatedControl)) {
        LogWarning(LOG_P25, "RF grant talkgroup steering requires non-dedicated control; disabling it.");
        m_allowRFGrantTGSteering = false;
    }
    m_control->m_ctrlTSDUMBF = !control["disableTSDUMBF"].as<bool>(false);
    if (m_isModemDFSI)
        m_control->m_ctrlTSDUMBF = false; // force single block TSDUs for DFSI mode
    m_control->m_ctrlTimeDateAnn = control["enableTimeDateAnn"].as<bool>(false);
    m_control->m_redundantImmediate = control["redundantImmediate"].as<bool>(true);
    m_control->m_redundantGrant = control["redundantGrantTransmit"].as<bool>(false);
    m_ccDebug = control["debug"].as<bool>(false);

    m_ccNotifyActiveTG = control["notifyActiveTG"].as<bool>(true);

    m_allowExplicitSourceId = p25Protocol["allowExplicitSourceId"].as<bool>(false);
    m_convNetGrantDemand = p25Protocol["convNetGrantDemand"].as<bool>(false);

    uint32_t ccBcstInterval = p25Protocol["control"]["interval"].as<uint32_t>(300U);
    m_control->m_adjSiteUpdateInterval += ccBcstInterval;

    m_control->m_disableGrantSrcIdCheck = p25Protocol["control"]["disableGrantSourceIdCheck"].as<bool>(false);
    m_disableAdjSiteBroadcast = p25Protocol["disableAdjSiteBroadcast"].as<bool>(false);

    yaml::Node controlCh = rfssConfig["controlCh"];
    m_notifyCC = controlCh["notifyEnable"].as<bool>(false);

    // voice on control forcibly disables CC notification; and force enable redundant grant
    if (m_voiceOnControl) {
        m_control->m_redundantGrant = true;
        m_notifyCC = false;
    }

    m_forceAllowTG0 = p25Protocol["forceAllowTG0"].as<bool>(false);
    if (m_forceAllowTG0) {
        LogWarning(LOG_P25, "TGID 0 (P25 blackhole talkgroup) will be allowed. This is not recommended, and can cause undesired behavior, it is typically only needed by poorly behaved systems.");
    }

    m_immediateCallTerm = p25Protocol["immediateCallTerm"].as<bool>(true);
    m_explicitTDUGrantRelease = p25Protocol["explicitTDUGrantRelease"].as<bool>(true);
    m_disableDenyResponse = p25Protocol["disableDenyResponse"].as<bool>(false);

    yaml::Node radioAlias = p25Protocol["radioAlias"];
    m_voice->m_radioAliasEnabled = radioAlias["enable"].as<bool>(false);
    m_voice->m_motRadioAlias = radioAlias["motorola"].as<bool>(false);

    /*
    ** Voice Silence and Frame Loss Thresholds
    */
    m_voice->m_silenceThreshold = p25Protocol["silenceThreshold"].as<uint32_t>(DEFAULT_SILENCE_THRESHOLD);
    if (m_voice->m_silenceThreshold > MAX_P25_VOICE_ERRORS) {
        LogWarning(LOG_P25, "Silence threshold > %u, defaulting to %u", MAX_P25_VOICE_ERRORS, DEFAULT_SILENCE_THRESHOLD);
        m_voice->m_silenceThreshold = DEFAULT_SILENCE_THRESHOLD;
    }

    // either MAX_P25_VOICE_ERRORS or 0 will disable the threshold logic
    if (m_voice->m_silenceThreshold == 0) {
        LogWarning(LOG_P25, "Silence threshold set to zero, defaulting to %u", MAX_P25_VOICE_ERRORS);
        m_voice->m_silenceThreshold = MAX_P25_VOICE_ERRORS;
    }
    m_frameLossThreshold = (uint8_t)p25Protocol["frameLossThreshold"].as<uint32_t>(DEFAULT_FRAME_LOSS_THRESHOLD);
    if (m_frameLossThreshold == 0U) {
        m_frameLossThreshold = 1U;
    }

    if (m_frameLossThreshold > DEFAULT_FRAME_LOSS_THRESHOLD * 2U) {
        LogWarning(LOG_P25, "Frame loss threshold may be excessive, default is %u, configured is %u", DEFAULT_FRAME_LOSS_THRESHOLD, m_frameLossThreshold);
    }

    m_disableNetworkHDU = p25Protocol["disableNetworkHDU"].as<bool>(false);
    m_hideRemoteGrantLog = p25Protocol["hideRemoteGrantLog"].as<bool>(false);

    /*
    ** CC Service Class
    */
    uint8_t serviceClass = ServiceClass::VOICE | ServiceClass::DATA;
    if (m_enableControl) {
        if (!m_sndcpSupport)
            serviceClass = ServiceClass::VOICE;
        serviceClass |= ServiceClass::REG;
    }

    /*
    ** Site Data
    */
    int8_t lto = (int8_t)systemConf["localTimeOffset"].as<int32_t>(0);
    m_siteData = SiteData(netId, sysId, rfssId, siteId, 0U, channelId, channelNo, serviceClass, lto);
    m_siteData.setCallsign(cwCallsign);

    bool disableUnitRegTimeout = p25Protocol["disableUnitRegTimeout"].as<bool>(false);
    uint32_t wuidValidity = p25Protocol["wuidValidity"].as<uint32_t>(0U);
    if (wuidValidity > 0xFFU) {
        LogWarning(LOG_P25, "WUID validity value exceeds 8 bits, defaulting to 0 (4 hours).");
        wuidValidity = 0U;
    }
    disableUnitRegTimeout = disableUnitRegTimeout || wuidValidity == 0xFFU;
    if (disableUnitRegTimeout)
        wuidValidity = 0xFFU;

    m_siteData.setWuidValidity((uint8_t)wuidValidity);
    if (!disableUnitRegTimeout) {
        const uint32_t wuidValiditySeconds = (4U * 60U * 60U) + (wuidValidity * 30U * 60U);
        m_affiliations->setUnitRegTimeout(wuidValiditySeconds);
    }
    m_affiliations->setDisableUnitRegTimeout(disableUnitRegTimeout);

    lc::LC::setSiteData(m_siteData);
    lc::TDULC::setSiteData(m_siteData);

    lc::TSBK::setCallsign(cwCallsign);
    lc::TSBK::setSiteData(m_siteData);

    std::vector<::lookups::IdenTable> entries = m_idenTable->list();
    for (auto entry : entries) {
        if (entry.channelId() == channelId) {
            m_idenEntry = entry;
            break;
        }
    }

    m_siteData.setChCnt((uint8_t)m_affiliations->rfCh()->rfChSize());

    m_controlChData = controlChData;

    bool disableGrpAffTimeout = p25Protocol["disableGrpAffTimeout"].as<bool>(false);
    m_affiliations->setDisableGrpAffTimeout(disableGrpAffTimeout);
    // set the grant release callback
    m_affiliations->setReleaseGrantCallback([=](uint32_t chNo, uint32_t srcId, uint32_t dstId, uint8_t slot) {
        const bool networkGrant = m_affiliations->isNetGranted(dstId);
        const bool unitToUnit = !m_affiliations->isGroup(dstId);
        if (!m_authoritative && networkGrant && m_network != nullptr) {
            m_network->writeGrantRelease(modem::DVM_STATE::STATE_P25, srcId, dstId, slot, unitToUnit);
        }

        m_control->m_telIntGrants.erase(dstId);

        // clear the TG permit on the selected remote voice channel
        ::lookups::VoiceChData voiceChData = m_affiliations->rfCh()->getRFChData(chNo);
        if (voiceChData.isValidCh() && !voiceChData.address().empty() && voiceChData.port() > 0 &&
            chNo != m_siteData.channelNo()) {
            json::object req = json::object();
            dstId = 0U; // clear TG value
            req["dstId"].set<uint32_t>(dstId);

            g_RPC->req(RPC_PERMIT_P25_TG, req, nullptr, voiceChData.address(), voiceChData.port());
        }
        else if (chNo != m_siteData.channelNo()) {
            ::LogError(LOG_P25, P25_TSDU_STR ", TSBKO, IOSP_GRP_VCH (Group Voice Channel Grant), failed to clear TG permit, chNo = %u", chNo);
        }
    });

    // set the unit deregistration callback
    m_affiliations->setUnitDeregCallback([=](uint32_t srcId, bool automatic) {
        if (m_network != nullptr)
            m_network->announceUnitDeregistration(srcId);

        // fire off a U_REG_CMD to get the SU to re-affiliate
        if (m_enableControl && automatic) {
            m_control->writeRF_TSDU_U_Reg_Cmd(srcId);
        }
    });

    // set the In-Call Control function callback
    if (m_network != nullptr) {
        m_network->setP25ICCCallback([=](network::NET_ICC::ENUM command, uint32_t dstId,
            uint32_t peerId, uint32_t ssrc, uint32_t streamId) { processInCallCtrl(command, dstId); });
    }

    // throw a warning if we are notifying a CC of our presence (this indicates we're a VC) *AND* we have the control
    // enable flag set
    if (m_enableControl && m_notifyCC) {
        LogWarning(LOG_P25, "We are configured as a dedicated trunked voice channel but, have control data enabled. Don't do this, control data for a dedicated trunked voice channel should be disabled. This can cause unintended behavior.");
    }

    m_ignorePktAdmission = p25Protocol["ignorePktAdmission"].as<bool>(false);
    if (m_ignorePktAdmission)
        LogWarning(LOG_P25, "Ignoring network packet admission checks. You really shouldn't do this, it may cause odd behavior with network traffic, proceed with caution.");

    if (printOptions) {
        LogInfo("    Silence Threshold: %u (%.1f%%)", m_voice->m_silenceThreshold, float(m_voice->m_silenceThreshold) / 12.33F);
        LogInfo("    Frame Loss Threshold: %u", m_frameLossThreshold);

        if (m_enableControl) {
            LogInfo("    Ack Requests: %s", m_ackTSBKRequests ? "yes" : "no");
            if (m_control->m_disableGrantSrcIdCheck) {
                LogInfo("    Disable Grant Source ID Check: yes");
            }
            LogInfoEx(LOG_P25, "Host is configured to operate as a P25 control channel.");
        }

        if (m_controlOnly) {
            LogInfo("    Control Data Only: yes");
        }

        if (m_isModemDFSI && m_dfsiFDX) {
            LogInfo("    DFSI Full Duplex: yes");
        }

        if (m_forceAllowTG0) {
            LogInfo("    Force Allow TGID 0: yes");
        }

        LogInfo("    Patch Super Group: $%04X", m_control->m_patchSuperGroup);
        LogInfo("    Announcement Group: $%04X", m_control->m_announcementGroup);
        if (m_defaultNetIdleTalkgroup != 0U) {
            LogInfo("    Default Network Idle Talkgroup: %u", m_defaultNetIdleTalkgroup);
        }

        LogInfo("    Notify Control: %s", m_notifyCC ? "yes" : "no");
        if (m_disableNetworkHDU) {
            LogInfo("    Disable Network HDUs: yes");
        }
        if (m_hideRemoteGrantLog) {
            LogInfo("    Hide Remote Grant Demand Logging: yes");
        }
        if (!m_control->m_ctrlTSDUMBF) {
            LogInfo("    Disable Multi-Block TSDUs: yes");
        }
        if (m_allowRFGrantTGSteering) {
            LogInfo("    RF Grant Talkgroup Steering: yes");
        }
        LogInfo("    Time/Date Announcement TSBK: %s", m_control->m_ctrlTimeDateAnn ? "yes" : "no");

        LogInfo("    Inhibit Unauthorized: %s", m_inhibitUnauth ? "yes" : "no");
        LogInfo("    Legacy Group Grant: %s", m_legacyGroupGrnt ? "yes" : "no");
        LogInfo("    Legacy Group Registration: %s", m_legacyGroupReg ? "yes" : "no");
        LogInfo("    Verify Affiliation: %s", m_control->m_verifyAff ? "yes" : "no");
        LogInfo("    Verify Registration: %s", m_control->m_verifyReg ? "yes" : "no");
        LogInfo("    Require LLA for Registration: %s", m_control->m_requireLLAForReg ? "yes" : "no");

        LogInfo("    SNDCP Support: %s", m_sndcpSupport ? "yes" : "no");

        LogInfo("    Ignore Data PDU CRC Error: %s", m_ignorePDUCRC ? "yes" : "no");
        LogInfo("    Ignore Affiliation Check: %s", m_ignoreAffiliationCheck ? "yes" : "no");
        LogInfo("    No Status ACK: %s", m_control->m_noStatusAck ? "yes" : "no");
        LogInfo("    No Message ACK: %s", m_control->m_noMessageAck ? "yes" : "no");
        LogInfo("    Unit-to-Unit Availability Check: %s", m_control->m_unitToUnitAvailCheck ? "yes" : "no");
        LogInfo("    Telephone Interconnect: %s", m_control->m_telephoneInterconnect ? "yes" : "no");
        LogInfo("    Explicit Source ID Support: %s", m_allowExplicitSourceId ? "yes" : "no");
        LogInfo("    Conventional Network Grant Demand: %s", m_convNetGrantDemand ? "yes" : "no");
        LogInfo("    Demand Unit Registration for Refused Affiliation: %s", m_demandUnitRegForRefusedAff ? "yes" : "no");

        LogInfo("    Immediate Call Termination: %s", m_immediateCallTerm ? "yes" : "no");
        LogInfo("    Explicit TDU Grant Release: %s", m_explicitTDUGrantRelease ? "yes" : "no");

        LogInfo("    Radio Alias Enabled: %s", m_voice->m_radioAliasEnabled ? "yes" : "no");
        if (m_voice->m_radioAliasEnabled) {
            LogInfo("    Motorola Radio Alias: %s", m_voice->m_motRadioAlias ? "yes" : "no");
        }

        LogInfo("    Notify VCs of Active TGs: %s", m_ccNotifyActiveTG ? "yes" : "no");

        if (disableGrpAffTimeout) {
            LogInfo("    Disable Group Affiliation Timeout: yes");
        }

        if (disableUnitRegTimeout) {
            LogInfo("    Disable Unit Registration Timeout: yes");
        }

        if (m_disableAdjSiteBroadcast) {
            LogInfo("    Disable Adjacent Site Broadcast: yes");
        }

        LogInfo("    Redundant Immediate: %s", m_control->m_redundantImmediate ? "yes" : "no");
        if (m_control->m_redundantGrant) {
            LogInfo("    Redundant Grant Transmit: yes");
        }

        if (m_ccDebug) {
            LogInfo("    Control Message Debug: yes");
        }

        if (m_ignorePktAdmission) {
            LogInfo("    Ignore Network Packet Admission: yes");
        }
    }

    // are we overriding the NAC for split NAC operations?
    uint32_t txNAC = (uint32_t)::strtoul(systemConf["config"]["txNAC"].as<std::string>("F7E").c_str(), NULL, 16);
    if (txNAC != NAC_DIGITAL_SQ && txNAC != m_nac) {
        LogInfoEx(LOG_P25, "Split NAC operations, setting Tx NAC to $%03X", txNAC);
        m_txNAC = txNAC;
        m_nid.setTxNAC(m_txNAC);
    }

    if (m_voice != nullptr) {
        m_voice->resetRF();
        m_voice->resetNet();
    }

    if (m_data != nullptr) {
        m_data->resetRF();
    }
}

/* Process a data frame from the RF interface. */

bool Control::processFrame(uint8_t* data, uint32_t len)
{
    assert(data != nullptr);

    if (len == 0U)
        return false;

    if (data[0U] == modem::TAG_LOST) {
        if (m_frameLossCnt > m_frameLossThreshold) {
            m_frameLossCnt = 0U;

            processFrameLoss(RF_LOSS_TYPE_EXCEEDED_FRAME_THRESHOLD);

            return false;
        }
        else {
            // increment the frame loss count by one for audio or data; otherwise drop
            // packets
            if (m_rfState == RS_RF_AUDIO || m_rfState == RS_RF_DATA) {
                m_rfLossWatchdog.start();
                ++m_frameLossCnt;

                // a loss breaks the observed LDU sequence without ending the call
                if (m_rfState == RS_RF_AUDIO)
                    m_voice->m_lastDUID = DUID::TDU;
            }
            else {
                m_frameLossCnt = 0U;
                m_rfState = RS_RF_LISTENING;

                m_voice->resetRF();
                m_data->resetRF();

                return false;
            }
        }

        // loss notifications contain only a tag, not a sync flag or RF payload
        return false;
    }

    // the TDU is the shortest RF frame, including over-the-air status bits
    if (len < P25_TDU_FRAME_LENGTH_BYTES + 2U)
        return false;

    bool sync = data[1U] == 0x01U;

    if (m_rfState == RS_RF_AUDIO || m_rfState == RS_RF_DATA) {
        // if RF TG hang is disabled, keep the loss watchdog alive from inbound
        // RF frames so abrupt stream loss can still recover state.
        if (m_rfTGHang.getTimeout() == 0U || m_rfLossWatchdog.isRunning()) {
            m_rfLossWatchdog.start();
        }
    }

    if (!sync && m_rfState == RS_RF_LISTENING) {
        uint8_t syncBytes[P25_SYNC_LENGTH_BYTES];
        ::memcpy(syncBytes, data + 2U, P25_SYNC_LENGTH_BYTES);

        uint8_t errs = 0U;
        for (uint8_t i = 0U; i < P25_SYNC_LENGTH_BYTES; i++)
            errs += Utils::countBits8(syncBytes[i] ^ P25_SYNC_BYTES[i]);

        if (errs >= MAX_SYNC_BYTES_ERRS) {
/*
            LogWarning(LOG_RF, "P25, possible sync word rejected, errs = %u, sync word = %02X %02X %02X %02X %02X %02X", errs,
                syncBytes[0U], syncBytes[1U], syncBytes[2U], syncBytes[3U], syncBytes[4U], syncBytes[5U]);
*/
            return false;
        }
        else {
            LogWarning(LOG_RF, "P25, possible sync word, errs = %u, sync word = %02X %02X %02X %02X %02X %02X", errs,
                syncBytes[0U], syncBytes[1U], syncBytes[2U], syncBytes[3U], syncBytes[4U], syncBytes[5U]);

            sync = true; // we found a completly valid sync with no errors...
        }
    }

    if (sync && m_debug) {
        Utils::symbols("!!! *Rx P25", data + 2U, len - 2U);
    }

    // Decode the NID
    bool valid = m_nid.decode(data + 2U);

    if (!valid && m_rfState == RS_RF_LISTENING)
        return false;

    // if the controller is currently in an reject state; block any RF traffic
    if (valid && m_rfState == RS_RF_REJECTED)
        return false;

    DUID::E duid = m_nid.getDUID();

    // have we got RSSI bytes (or error count for DFSI) on the end of a P25 LDU?
    if ((duid == DUID::LDU1 || duid == DUID::LDU2) && len == (P25_LDU_FRAME_LENGTH_BYTES + 4U)) {
        if (m_isModemDFSI) {
            uint16_t raw = 0U;
            raw |= (data[218U] << 8) & 0xFF00U;
            raw |= (data[219U] << 0) & 0x00FFU;

            m_voice->m_dfsiReportedErrs = raw;
        } else {
            uint16_t raw = 0U;
            raw |= (data[218U] << 8) & 0xFF00U;
            raw |= (data[219U] << 0) & 0x00FFU;

            // Convert the raw RSSI to dBm
            int rssi = m_rssiMapper->interpolate(raw);
            if (m_verbose) {
                LogInfoEx(LOG_RF, "P25, raw RSSI = %u, reported RSSI = %d dBm", raw, rssi);
            }

            // RSSI is always reported as positive
            m_rssi = (rssi >= 0) ? rssi : -rssi;

            if (m_rssi > m_minRSSI)
                m_minRSSI = m_rssi;
            if (m_rssi < m_maxRSSI)
                m_maxRSSI = m_rssi;

            m_aveRSSI += m_rssi;
            m_rssiCount++;
        }
    }

    if (m_debug) {
        LogDebug(LOG_RF, "P25, rfState = %u, netState = %u, DUID = %u, lastDUID = %u", m_rfState, m_netState, duid, m_voice->m_lastDUID);
    }

    // are we interrupting a running CC?
    if (m_ccRunning) {
        if (duid != DUID::TSDU) {
            m_ccHalted = true;
        }
    }

    bool ret = false;

    // handle individual DUIDs
    switch (duid) {
        case DUID::HDU:
        case DUID::LDU1:
        case DUID::VSELP1:
        case DUID::VSELP2:
        case DUID::LDU2:
            if (m_controlOnly) {
                if (m_debug) {
                    LogDebug(LOG_RF, "CC only mode, ignoring HDU/LDU from RF");
                }
                break;
            }

            if (!m_dedicatedControl || m_control->m_convFallback)
                ret = m_voice->process(data, len);
            else {
                if (m_voiceOnControl && m_affiliations->isChBusy(m_siteData.channelNo()))
                    ret = m_voice->process(data, len);
            }
            break;

        case DUID::TDU:
        case DUID::TDULC:
            m_frameLossCnt = 0U;
            ret = m_voice->process(data, len);
            break;

        case DUID::PDU:
            ret = m_data->process(data, len);
            break;

        case DUID::TSDU:
            ret = m_control->process(data, len);
            break;

        default:
            LogError(LOG_RF, "P25 unhandled DUID, duid = $%02X", duid);
            return false;
    }

    return ret;
}

/* Get the frame data length for the next frame in the data ring buffer. */

uint32_t Control::peekFrameLength()
{
    std::lock_guard<std::mutex> lock(s_queueLock);

    if (m_txQueue.isEmpty() && m_txImmQueue.isEmpty())
        return 0U;

    uint8_t length[2U];
    ::memset(length, 0x00U, 2U);

    uint16_t len = 0U;

    // tx immediate queue takes priority
    if (!m_txImmQueue.isEmpty()) {
        m_txImmQueue.peek(length, 2U);
        len = (length[0U] << 8) + length[1U];
    }
    else {
        m_txQueue.peek(length, 2U);
        len = (length[0U] << 8) + length[1U];
    }

    return len;
}

/* Helper to determine whether or not the internal frame queue is full. */

bool Control::isQueueFull()
{
    if (m_txQueue.isEmpty() && m_txImmQueue.isEmpty())
        return false;

    // tx immediate queue takes priority
    if (!m_txImmQueue.isEmpty()) {
        uint32_t space = m_txImmQueue.freeSpace();
        if (space < (P25_LDU_FRAME_LENGTH_BYTES + 1U))
            return true;
    }
    else {
        uint32_t space = m_txQueue.freeSpace();
        if (space < (P25_LDU_FRAME_LENGTH_BYTES + 1U))
            return true;
    }

    return false;
}

/* Get frame data from data ring buffer. */

uint32_t Control::getFrame(uint8_t* data, bool *imm)
{
    assert(data != nullptr);

    std::lock_guard<std::mutex> lock(s_queueLock);

    if (m_txQueue.isEmpty() && m_txImmQueue.isEmpty())
        return 0U;

    uint8_t length[2U];
    ::memset(length, 0x00U, 2U);

    uint16_t len = 0U;

    // tx immediate queue takes priority
    if (!m_txImmQueue.isEmpty()) {
        if (imm != nullptr)
            *imm = true;

        m_txImmQueue.get(length, 2U);
        len = (length[0U] << 8) + length[1U];

        m_txImmQueue.get(data, len);
    }
    else {
        if (imm != nullptr)
            *imm = false;

        m_txQueue.get(length, 2U);
        len = (length[0U] << 8) + length[1U];

        m_txQueue.get(data, len);
    }

    return len;
}

/* Helper to write end of voice call frame data. */

bool Control::writeRF_VoiceEnd()
{
    if (m_netState == RS_NET_IDLE && m_rfState == RS_RF_LISTENING) {
        if (m_tailOnIdle) {
            bool ret = false;
            if (m_netState == RS_NET_IDLE && m_rfState == RS_RF_LISTENING) {
                m_voice->writeRF_EndOfVoice();

                // this should have been cleared by writeRF_EndOfVoice; but if it hasn't clear it
                // to prevent badness
                if (m_voice->m_hadVoice) {
                    m_voice->m_hadVoice = false;
                }

                m_tailOnIdle = false;
                if (m_network != nullptr)
                    m_network->resetP25();

                ret = true;
            }

            if (!m_enableControl && m_duplex) {
                writeRF_Nulls();
            }

            return ret;
        }
    }

    return false;
}

/* Updates the processor. */

void Control::clock()
{
    uint32_t ms = m_interval.elapsed();
    m_interval.start();

    if (m_network != nullptr) {
        processNetwork();

        if (m_network->getStatus() == network::NET_STAT_RUNNING) {
            m_siteData.setNetActive(true);
        }
        else {
            m_siteData.setNetActive(false);
        }

        lc::TDULC::setSiteData(m_siteData);
        lc::TSBK::setSiteData(m_siteData);
    }

    // if we have control enabled; do clocking to generate a CC data stream
    if (m_enableControl) {
        if (m_ccRunning && !m_ccPacketInterval.isRunning()) {
            m_ccPacketInterval.start();
        }

        if (m_ccHalted) {
            if (!m_ccRunning) {
                m_ccHalted = false;
                m_ccPrevRunning = m_ccRunning;
            }
        }
        else {
            m_ccPacketInterval.clock(ms);
            if (!m_ccPacketInterval.isRunning()) {
                m_ccPacketInterval.start();
            }

            if (m_ccPacketInterval.isRunning() && m_ccPacketInterval.hasExpired()) {
                if (m_ccRunning) {
                    writeRF_ControlData();
                }

                m_ccPacketInterval.start();
            }
        }

        if (m_ccPrevRunning && !m_ccRunning) {
            writeRF_ControlEnd();
            m_ccPrevRunning = m_ccRunning;
        }
    }

    // handle timeouts and hang timers
    m_control->clock(ms);
    m_rfTimeoutTimer.clock(ms);
    m_netTimeoutTimer.clock(ms);
    m_rfVoiceCallTermTimeout.clock(ms);

    if (m_rfTimeoutTimer.isRunning() && m_rfTimeoutTimer.hasExpired()) {
        if (!m_rfTimeout) {
            LogInfoEx(LOG_RF, "traffic timeout timer has expired, traffic will not transmit");
            m_rfTimeout = true;
        }
    }

    if (m_rfTGHang.isRunning()) {
        m_rfTGHang.clock(ms);

        if (m_rfTGHang.hasExpired()) {
            m_rfTGHang.stop();
            if (m_verbose) {
                LogInfoEx(LOG_RF, "talkgroup hang has expired, lastDstId = %u", m_rfLastDstId);
            }
            m_rfLastDstId = 0U;
            m_rfLastSrcId = 0U;

            // message-trunked U2U and telephone interconnect permits are held
            // for the whole call and only cleared by the control channel
            if (!m_authoritative && m_permittedDstId != 0U && !m_permittedTelInt && !m_permittedU2U) {
                m_permittedDstId = 0U;
            }

            // has the talkgroup hang timer expired while the modem is in a non-listening state?
            if (m_rfState != RS_RF_LISTENING) {
                processFrameLoss(RF_LOSS_TYPE_TG_HANG_NOT_LISTENING);
            }
        }
    }

    if (m_rfState == RS_RF_AUDIO || m_rfState == RS_RF_DATA) {
        if (m_rfLossWatchdog.isRunning()) {
            m_rfLossWatchdog.clock(ms);

            if (m_rfLossWatchdog.hasExpired()) {
                m_rfLossWatchdog.stop();

                processFrameLoss(RF_LOSS_TYPE_LOSS_WATCHDOG);
            }
        }
    }

    if (m_netTimeoutTimer.isRunning() && m_netTimeoutTimer.hasExpired()) {
        if (!m_netTimeout) {
            LogInfoEx(LOG_NET, "timeout timer has expired, traffic will not transmit");
            m_netTimeout = true;
        }
    }

    if (m_authoritative) {
        if (m_netTGHang.isRunning()) {
            m_netTGHang.clock(ms);

            if (m_netTGHang.hasExpired()) {
                m_netTGHang.stop();
                if (m_verbose) {
                    LogInfoEx(LOG_NET, "talkgroup hang has expired, lastDstId = %u", m_netLastDstId);
                }

                // if the group is still granted at this point -- forcibly release it
                if (m_affiliations->isGranted(m_netLastDstId)) {
                    if (!m_dedicatedControl) {
                        m_affiliations->releaseGrant(m_netLastDstId, false);
                        if (m_network != nullptr)
                            m_network->resetP25();
                    }
                }

                if (m_network != nullptr)
                    m_network->resetP25();

                m_netState = RS_NET_IDLE;
                m_tailOnIdle = true;

                m_voice->resetNet();
                m_data->resetReceivedBlocks();

                m_netTimeoutTimer.stop();
                m_netTimeout = false;
                m_networkWatchdog.stop();

                m_netLastDstId = 0U;
                m_netLastSrcId = 0U;
            }
        }
    }
    else {
        m_netTGHang.stop();
    }

    if (m_rfVoiceCallTermTimeout.isRunning() && m_rfVoiceCallTermTimeout.hasExpired()) {
        m_rfVoiceCallTermTimeout.stop();


        p25::lc::LC lc = p25::lc::LC();
        lc.setLCO(P25DEF::LCO::GROUP);
        lc.setDstId(m_rfCallTermDstId);
        lc.setSrcId(m_rfCallTermSrcId);

        p25::data::LowSpeedData lsd = p25::data::LowSpeedData();

        uint8_t controlByte = 0x00U;
        m_network->writeP25TDU(lc, lsd);

        m_rfCallTermDstId = 0U;
        m_rfCallTermSrcId = 0U;
    }

    if (m_networkWatchdog.isRunning()) {
        m_networkWatchdog.clock(ms);

        if (m_networkWatchdog.hasExpired() && !(m_netState == RS_NET_IDLE && m_rfState != RS_RF_LISTENING)) {
            if (m_netState == RS_NET_AUDIO) {
                if (m_voice->m_netFrames > 0.0F) {
                    ::LogWarning(LOG_NET, "network watchdog has expired, %.1f seconds, %u%% packet loss",
                        float(m_voice->m_netFrames) / 50.0F, (m_voice->m_netLost * 100U) / m_voice->m_netFrames);
                    ::ActivityLogEx(LOG_P25, false, "network watchdog has expired, %.1f seconds, %u%% packet loss",
                        float(m_voice->m_netFrames) / 50.0F, (m_voice->m_netLost * 100U) / m_voice->m_netFrames);
                }
            }
            else {
                ::LogWarning(LOG_NET, "network watchdog has expired");
                ::ActivityLogEx(LOG_P25, false, "network watchdog has expired");
            }

            m_networkWatchdog.stop();
            m_affiliations->releaseGrant(m_voice->m_netLC.getDstId(), false);

            if (m_network != nullptr)
                m_network->resetP25();

            m_netState = RS_NET_IDLE;
            m_tailOnIdle = true;

            m_voice->resetNet();
            m_data->resetReceivedBlocks();

            m_netTimeoutTimer.stop();
            m_netTimeout = false;
        }
    }

    handleDataChannelKeepAlive(ms);

    // reset states if we're in a rejected state and we're a control channel
    if (m_rfState == RS_RF_REJECTED && m_enableControl && m_dedicatedControl) {
        clearRFReject();
    }

    if (m_frameLossCnt > 0U && m_rfState == RS_RF_LISTENING)
        m_frameLossCnt = 0U;
    if (m_frameLossCnt >= m_frameLossThreshold && (m_rfState == RS_RF_AUDIO || m_rfState == RS_RF_DATA)) {
        processFrameLoss(RF_LOSS_TYPE_EXCEEDED_FRAME_THRESHOLD);
    }

    // clock data and trunking
    if (m_data != nullptr) {
        m_data->clock(ms);
    }
}

/* Updates the adj. site tables and affiliations. */

void Control::clockSiteData(uint32_t ms)
{
    if (m_enableControl) {
        // clock all the grant timers
        m_affiliations->clock(ms);
    }

    if (m_control != nullptr) {
        // do we need to network announce ourselves?
        if (!m_adjSiteUpdate.isRunning()) {
            m_control->writeAdjSSNetwork();
            m_adjSiteUpdate.start();
        }

        m_adjSiteUpdate.clock(ms);
        if (m_adjSiteUpdate.isRunning() && m_adjSiteUpdate.hasExpired()) {
            if (m_rfState == RS_RF_LISTENING && m_netState == RS_NET_IDLE) {
                m_control->writeAdjSSNetwork();
                if (m_network != nullptr) {
                    // network announce our unit registration table if we have one
                    if (m_affiliations->unitRegSize() > 0) {
                        auto regs = m_affiliations->unitRegTable();
                        m_network->announceUnitRegUpdate(regs);
                    }

                    // network announce our affiliation table if we have one
                    if (m_affiliations->grpAffSize() > 0) {
                        auto affs = m_affiliations->grpAffTable();
                        m_network->announceAffiliationUpdate(affs);
                    }
                }
                m_adjSiteUpdate.start();
            }
        }

        if (m_enableControl) {
            // clock adjacent site and SCCB update timers
            m_control->m_adjSiteUpdateTimer.clock(ms);
            if (m_control->m_adjSiteUpdateTimer.isRunning() && m_control->m_adjSiteUpdateTimer.hasExpired()) {
                if (m_control->m_adjSiteUpdateCnt.size() > 0) {
                    // update adjacent site data
                    for (auto &entry : m_control->m_adjSiteUpdateCnt) {
                        uint8_t siteId = entry.first;
                        uint8_t updateCnt = entry.second;
                        if (updateCnt > 0U) {
                            updateCnt--;
                        }

                        if (updateCnt == 0U) {
                            SiteData siteData = m_control->m_adjSiteTable[siteId];
                            LogWarning(LOG_NET, "P25, Adjacent Site Status Expired, no data [FAILED], sysId = $%03X, rfss = $%02X, site = $%02X, chNo = %u-%u, svcClass = $%02X",
                                siteData.sysId(), siteData.rfssId(), siteData.siteId(), siteData.channelId(), siteData.channelNo(), siteData.serviceClass());
                        }

                        entry.second = updateCnt;
                    }
                }

                if (m_control->m_sccbUpdateCnt.size() > 0) {
                    // update SCCB data
                    for (auto& entry : m_control->m_sccbUpdateCnt) {
                        uint16_t channel = entry.first;
                        uint8_t updateCnt = entry.second;
                        if (updateCnt > 0U) {
                            updateCnt--;
                        }

                        if (updateCnt == 0U) {
                            SiteData siteData = m_control->m_sccbTable[channel];
                            LogWarning(LOG_NET, "P25, Secondary Control Channel Expired, no data [FAILED], sysId = $%03X, rfss = $%02X, site = $%02X, chNo = %u-%u, svcClass = $%02X",
                                siteData.sysId(), siteData.rfssId(), siteData.siteId(), siteData.channelId(), siteData.channelNo(), siteData.serviceClass());
                        }

                        entry.second = updateCnt;
                    }
                }

                m_control->m_adjSiteUpdateTimer.setTimeout(m_control->m_adjSiteUpdateInterval);
                m_control->m_adjSiteUpdateTimer.start();
            }

            if (m_ccNotifyActiveTG) {
                if (!m_activeTGUpdate.isRunning()) {
                    m_activeTGUpdate.start();
                }

                m_activeTGUpdate.clock(ms);
                if (m_activeTGUpdate.isRunning() && m_activeTGUpdate.hasExpired()) {
                    m_activeTGUpdate.start();

                    // do we have any granted channels?
                    if (m_affiliations->getGrantedRFChCnt() > 0U) {
                        uint8_t activeCnt = m_affiliations->getGrantedRFChCnt();
                        std::unordered_map<uint32_t, uint32_t> grantTable = m_affiliations->grantTable();

                        // iterate dynamic channel grant table entries
                        json::array active = json::array();
                        for (auto entry : grantTable) {
                            uint32_t dstId = entry.first;
                            active.push_back(json::value((double)dstId));
                        }

                        std::unordered_map<uint32_t, ::lookups::VoiceChData> voiceChs = m_affiliations->rfCh()->rfChDataTable();
                        for (auto entry : voiceChs) {
                            ::lookups::VoiceChData voiceChData = entry.second;

                            // callback RPC to transmit active TG list to the voice channels
                            if (voiceChData.isValidCh() && !voiceChData.address().empty() && voiceChData.port() > 0) {
                                if (voiceChData.address() != "0.0.0.0") {
                                    json::object req = json::object();
                                    req["active"].set<json::array>(active);

                                    g_RPC->req(RPC_ACTIVE_P25_TG, req, [=](json::object& req, json::object& reply) {
                                        if (!req["status"].is<int>()) {
                                            ::LogError(LOG_P25, "failed to send active TG list to VC %s:%u, invalid RPC response", voiceChData.address().c_str(), voiceChData.port());
                                            return;
                                        }

                                        int status = req["status"].get<int>();
                                        if (status != network::NetRPC::OK) {
                                            ::LogError(LOG_P25, "failed to send active TG list to VC %s:%u", voiceChData.address().c_str(), voiceChData.port());
                                            if (req["message"].is<std::string>()) {
                                                std::string retMsg = req["message"].get<std::string>();
                                                ::LogError(LOG_P25, "RPC failed, %s", retMsg.c_str());
                                            }
                                        } 
                                        else
                                            ::LogInfoEx(LOG_P25, "VC %s:%u, active TG update, activeCnt = %u", voiceChData.address().c_str(), voiceChData.port(), activeCnt);
                                    }, voiceChData.address(), voiceChData.port());
                                }
                            }
                        }
                    } else {
                        std::unordered_map<uint32_t, ::lookups::VoiceChData> voiceChs = m_affiliations->rfCh()->rfChDataTable();
                        for (auto entry : voiceChs) {
                            ::lookups::VoiceChData voiceChData = entry.second;

                            // callback RPC to transmit active TG list to the voice channels
                            if (voiceChData.isValidCh() && !voiceChData.address().empty() && voiceChData.port() > 0) {
                                if (voiceChData.address() != "0.0.0.0") {
                                    json::object req = json::object();

                                    g_RPC->req(RPC_CLEAR_ACTIVE_P25_TG, req, [=](json::object& req, json::object& reply) {
                                        if (!req["status"].is<int>()) {
                                            ::LogError(LOG_P25, "failed to send clear active TG list to VC %s:%u, invalid RPC response", voiceChData.address().c_str(), voiceChData.port());
                                            return;
                                        }

                                        int status = req["status"].get<int>();
                                        if (status != network::NetRPC::OK) {
                                            ::LogError(LOG_P25, "failed to send clear active TG list to VC %s:%u", voiceChData.address().c_str(), voiceChData.port());
                                            if (req["message"].is<std::string>()) {
                                                std::string retMsg = req["message"].get<std::string>();
                                                ::LogError(LOG_P25, "RPC failed, %s", retMsg.c_str());
                                            }
                                        } 
                                        else
                                            ::LogInfoEx(LOG_P25, "VC %s:%u, clear active TG update", voiceChData.address().c_str(), voiceChData.port());
                                    }, voiceChData.address(), voiceChData.port());
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

/* Permits a TGID on a non-authoritative host. */

void Control::permittedTG(uint32_t dstId, bool dataPermit, bool telInt, uint32_t srcId, bool unitToUnit)
{
    if (m_authoritative) {
        return;
    }

    if (m_verbose) {
        if (dstId == 0U)
            LogInfoEx(LOG_P25, "non-authoritative TG unpermit");
        else
            LogInfoEx(LOG_P25, "non-authoritative TG permit, srcId = %u, dstId = %u, u2u = %u, telInt = %u",
                srcId, dstId, unitToUnit, telInt);
    }

    // if this a unpermit ensure we write TDUs
    if (m_permittedDstId != 0U && dstId == 0U) {
        for (uint8_t i = 0; i < 2; i++)
            writeRF_TDU(true);

        m_networkWatchdog.stop();
        m_voice->resetNet();
        m_data->resetReceivedBlocks();
        m_netState = RS_NET_IDLE;
    }

    m_permittedDstId = dstId;
    m_permittedSrcId = (dstId != 0U && unitToUnit) ? srcId : 0U;
    m_permittedU2U = (dstId != 0U) && unitToUnit;
    m_permittedTelInt = (dstId != 0U) && telInt;

    // is this a data permit?
    if (dataPermit && m_sndcpSupport) {
        m_data->sndcpInitialize(dstId);
    }

    // an SU directed here listens for outbound frame sync before it transmits
    // a packet; an idle data channel must therefore key up on its own
    if (dstId != 0U && dataPermit && m_sndcpSupport) {
        m_dataChPermitHold.start();
        m_dataChKeepAlive.start();
    }
    else {
        m_dataChPermitHold.stop();
        m_dataChKeepAlive.stop();
    }
}

/* Tests traffic identities against the current voice-channel permit. */

bool Control::isPermitted(uint32_t srcId, uint32_t dstId, bool group) const
{
    if (m_authoritative) {
        return true;
    }

    if (m_permittedU2U) {
        return !group && ((srcId == m_permittedSrcId && dstId == m_permittedDstId) || (srcId == m_permittedDstId && dstId == m_permittedSrcId));
    }

    return dstId == m_permittedDstId;
}

/* Determines whether this control channel currently owns grant decisions. */

bool Control::isGrantAuthoritative() const
{
    // A disconnected delegated controller resumes the existing local path.
    return m_authoritative || m_network == nullptr || !m_network->hasGrantAuthority();
}

/* Grants a TGID on a non-authoritative host. */

void Control::grantTG(uint32_t srcId, uint32_t dstId, bool grp)
{
    if (!m_enableControl) {
        return;
    }

    if (m_verbose) {
        LogInfoEx(LOG_P25, "network TG grant demand, srcId = %u, dstId = %u", srcId, dstId);
    }

    m_control->writeRF_TSDU_Grant(srcId, dstId, 4U, grp);
}

/* Clears the current operating RF state back to idle. */

void Control::clearRFReject()
{
    if (m_rfState == RS_RF_REJECTED) {
        m_txQueue.clear();

        m_voice->resetRF();
        m_voice->resetNet();

        m_data->resetRF();

        if (m_network != nullptr)
            m_network->resetP25();

        m_rfState = RS_RF_LISTENING;
    }
}

/* Flag indicating whether the processor or is busy or not. */

bool Control::isBusy() const
{
    return m_rfState != RS_RF_LISTENING || m_netState != RS_NET_IDLE;
}

/* Helper to change the debug and verbose state. */

void Control::setDebugVerbose(bool debug, bool verbose)
{
    m_debug = m_voice->m_debug = m_data->m_debug = m_control->m_debug = debug;
    m_verbose = m_voice->m_verbose = m_data->m_verbose = m_control->m_verbose = verbose;
}

/* Helper to get the last transmitted destination ID. */

uint32_t Control::getLastDstId() const
{
    if (m_rfLastDstId != 0U) {
        return m_rfLastDstId;
    }

    if (m_netLastDstId != 0U) {
        return m_netLastDstId;
    }

    return 0U;
}

/* Helper to get the last transmitted source ID. */

uint32_t Control::getLastSrcId() const
{
    if (m_rfLastSrcId != 0U) {
        return m_rfLastSrcId;
    }

    if (m_netLastSrcId != 0U) {
        return m_netLastSrcId;
    }

    return 0U;
}

// ---------------------------------------------------------------------------
//  Private Class Members
// ---------------------------------------------------------------------------

/* Add data frame to the data ring buffer. */

bool Control::addFrame(const uint8_t* data, uint32_t length, bool net, bool imm)
{
    assert(data != nullptr);

    std::lock_guard<std::mutex> lock(s_queueLock);

    if (!net) {
        if (m_rfTimeoutTimer.isRunning() && m_rfTimeoutTimer.hasExpired())
            return false;
    } else {
        if (m_netTimeoutTimer.isRunning() && m_netTimeoutTimer.hasExpired())
            return false;
    }

    if (m_debug) {
        Utils::symbols("!!! *Tx P25", data + 2U, length - 2U);
    }

    uint32_t fifoSpace = m_modem->getP25Space();

    // LogDebugEx(LOG_P25, "Control::addFrame()", "fifoSpace = %u", fifoSpace);

    // is this immediate data?
    if (imm) {
        // resize immediate queue if necessary (this shouldn't really ever happen)
        uint32_t space = m_txImmQueue.freeSpace();
        if (space < (length + 2U)) {
            if (!net) {
                uint32_t queueLen = m_txImmQueue.length();
                m_txImmQueue.resize(queueLen + P25_LDU_FRAME_LENGTH_BYTES);
                LogError(LOG_P25, "overflow in the P25 queue while writing imm data; queue free is %u, needed %u; resized was %u is %u, fifoSpace = %u", space, length, queueLen, m_txImmQueue.length(), fifoSpace);
                return false;
            }
            else {
                LogError(LOG_P25, "overflow in the P25 queue while writing imm network data; queue free is %u, needed %u, fifoSpace = %u", space, length, fifoSpace);
                return false;
            }
        }

        uint8_t lenBuffer[2U];
        if (length > 255U)
            lenBuffer[0U] = (length >> 8U) & 0xFFU;
        else
            lenBuffer[0U] = 0x00U;
        lenBuffer[1U] = length & 0xFFU;

        return m_txImmQueue.addData(lenBuffer, 2U) && m_txImmQueue.addData(data, length);
    }

    // resize queue if necessary (this shouldn't really ever happen)
    uint32_t space = m_txQueue.freeSpace();
    if (space < (length + 2U)) {
        if (!net) {
            uint32_t queueLen = m_txQueue.length();
            m_txQueue.resize(queueLen + P25_LDU_FRAME_LENGTH_BYTES);
            LogError(LOG_P25, "overflow in the P25 queue while writing data; queue free is %u, needed %u; resized was %u is %u, fifoSpace = %u", space, length, queueLen, m_txQueue.length(), fifoSpace);
            return false;
        }
        else {
            LogError(LOG_P25, "overflow in the P25 queue while writing network data; queue free is %u, needed %u, fifoSpace = %u", space, length, fifoSpace);
            return false;
        }
    }

    uint8_t lenBuffer[2U];
    if (length > 255U)
        lenBuffer[0U] = (length >> 8U) & 0xFFU;
    else
        lenBuffer[0U] = 0x00U;
    lenBuffer[1U] = length & 0xFFU;

    return m_txQueue.addData(lenBuffer, 2U) && m_txQueue.addData(data, length);
}

/* Process a data frames from the network. */

void Control::processNetwork()
{
    uint32_t length = 0U;
    bool ret = false;
    UInt8Array buffer = m_network->readP25(ret, length);
    if (!ret)
        return;
    if (length == 0U)
        return;
    if (buffer == nullptr) {
        m_network->resetP25();
        return;
    }

    if (m_netState != RS_NET_DATA) {
        // don't process network frames if the RF modem isn't in a listening state
        if (m_rfState != RS_RF_LISTENING && m_netState == RS_NET_IDLE) {
            m_networkWatchdog.start();
            return;
        }
    }

    bool grantDemand = (buffer[14U] & network::NET_CTRL_GRANT_DEMAND) == network::NET_CTRL_GRANT_DEMAND;
    bool grantDenial = (buffer[14U] & network::NET_CTRL_GRANT_DENIAL) == network::NET_CTRL_GRANT_DENIAL;
    bool grantEncrypt = (buffer[14U] & network::NET_CTRL_GRANT_ENCRYPT) == network::NET_CTRL_GRANT_ENCRYPT;
    bool unitToUnit = (buffer[14U] & network::NET_CTRL_U2U) == network::NET_CTRL_U2U;
    bool inbound = (buffer[14U] & network::NET_CTRL_ISP) == network::NET_CTRL_ISP;

    // process network message header
    DUID::E duid = (DUID::E)buffer[22U];
    uint8_t MFId = buffer[15U];

    // process raw P25 data bytes
    UInt8Array data;
    uint8_t frameLength = buffer[23U];

    if (!m_network->validateP25FrameLength(frameLength, length, duid)) {
        m_network->resetP25();
        return;
    }

    if (duid == DUID::PDU) {
        frameLength = length;
        data = std::unique_ptr<uint8_t[]>(new uint8_t[length]);
        ::memset(data.get(), 0x00U, length);
        ::memcpy(data.get(), buffer.get(), length);
    }
    else {
        if (frameLength <= 24) {
            data = std::unique_ptr<uint8_t[]>(new uint8_t[frameLength]);
            ::memset(data.get(), 0x00U, frameLength);
        }
        else {
            data = std::unique_ptr<uint8_t[]>(new uint8_t[frameLength]);
            ::memset(data.get(), 0x00U, frameLength);
            ::memcpy(data.get(), buffer.get() + 24U, frameLength);
        }
    }

    // is this a PDU?
    if (duid == DUID::PDU) {
        if (m_controlOnly) {
            if (m_debug) {
                LogDebug(LOG_NET, "CC only mode, ignoring PDU from network");
            }

            return;
        }

        m_networkWatchdog.start();

        uint32_t blockLength = GET_UINT24(buffer, 8U);
        uint8_t totalBlocks = data[20U] + 1U;
        uint8_t currentBlock = buffer[21U];

        if (m_debug) {
            LogDebug(LOG_NET, "P25, duid = $%02X, MFId = $%02X, blockLength = %u, len = %u", duid, MFId, blockLength, length);
        }

        if (!m_dedicatedControl)
            m_data->processNetwork(data.get(), frameLength, currentBlock, blockLength, totalBlocks);

        return;
    }

    // handle LDU, TDU or TSDU frame
    uint8_t lco = buffer[4U];

    uint32_t srcId = GET_UINT24(buffer, 5U);
    uint32_t dstId = GET_UINT24(buffer, 8U);

    uint32_t sysId = (buffer[11U] << 8) | (buffer[12U] << 0);
    uint32_t netId = GET_UINT24(buffer, 16U);

    uint8_t lsd1 = buffer[20U];
    uint8_t lsd2 = buffer[21U];

    FrameType::E frameType = FrameType::DATA_UNIT;

    // if the netId or sysId is missing; default to our netId and sysId
    if (netId == 0U) {
        netId = lc::LC::getSiteData().netId();
    }

    if (sysId == 0U) {
        sysId = lc::LC::getSiteData().sysId();
    }

    if (m_debug) {
        LogDebug(LOG_NET, "P25, duid = $%02X, lco = $%02X, MFId = $%02X, srcId = %u, dstId = %u, len = %u", duid, lco, MFId, srcId, dstId, length);
    }

    lc::LC control;
    data::LowSpeedData lsd;

    // is this a LDU1, is this the first of a call?
    if (duid == DUID::LDU1) {
        frameType = (FrameType::E)buffer[180U];

        if (m_debug) {
            LogDebug(LOG_NET, "P25, frameType = $%02X", frameType);
        }

        if (frameType == FrameType::HDU_VALID) {
            uint8_t algId = buffer[181U];
            uint32_t kid = (buffer[182U] << 8) | (buffer[183U] << 0);

            // copy MI data
            uint8_t mi[MI_LENGTH_BYTES];
            ::memset(mi, 0x00U, MI_LENGTH_BYTES);

            for (uint8_t i = 0; i < MI_LENGTH_BYTES; i++) {
                mi[i] = buffer[184U + i];
            }

            if (m_debug) {
                LogDebug(LOG_NET, "P25, HDU algId = $%02X, kId = $%02X", algId, kid);
                Utils::dump(1U, "P25, HDU Network MI", mi, MI_LENGTH_BYTES);
            }

            control.setAlgId(algId);
            control.setKId(kid);
            control.setMI(mi);
        }
    }

    control.setLCO(lco);
    control.setSrcId(srcId);
    control.setDstId(dstId);
    control.setMFId(MFId);

    control.setNetId(netId);
    control.setSysId(sysId);

    if (m_network != nullptr && m_network->disallowUnitToUnit()) {
        const bool privateCall = lco == LCO::PRIVATE || lco == LCO::PRIVATE_EXT;
        const bool voiceFrame = duid == DUID::HDU || duid == DUID::LDU1 || duid == DUID::LDU2;
        const bool callEnd = duid == DUID::TDU || duid == DUID::TDULC;

        // continuation frames such as LDU2 do not carry a voice-user LCO, so
        // retain rejection state until call end or a fresh group call header
        if (m_netRejectedU2UStream) {
            const bool newGroupCall = (duid == DUID::HDU || duid == DUID::LDU1) && !privateCall && !unitToUnit;
            if (newGroupCall) {
                m_netRejectedU2UStream = false;
            }
            else if (voiceFrame || callEnd) {
                if (callEnd)
                    m_netRejectedU2UStream = false;
                return;
            }
        }

        // reject network unit-to-unit calls if either a private call or unit-to-unit call is detected
        if (privateCall || unitToUnit) {
            if (voiceFrame) {
                m_netRejectedU2UStream = true;
                m_network->resetP25();
            }

            LogWarning(LOG_NET, "P25, rejecting network unit-to-unit call stream, lco = $%02X, srcId = %u, dstId = %u",
                lco, srcId, dstId);
            return;
        }
    }

    lsd.setLSD1(lsd1);
    lsd.setLSD2(lsd2);

    if (m_debug) {
        Utils::dump(2U, "* !!! P25 Network Frame", data.get(), frameLength);
    }

    // forward onto the specific processor for final processing and delivery
    switch (duid) {
        case DUID::HDU:
        case DUID::LDU1:
        case DUID::VSELP1:
        case DUID::VSELP2:
        case DUID::LDU2:
            if (m_controlOnly) {
                if (m_debug) {
                    LogDebug(LOG_NET, "CC only mode, ignoring HDU/LDU from network");
                }
                break;
            }

            m_networkWatchdog.start();

            m_voice->processNetwork(data.get(), frameLength, control, lsd, duid, frameType);
            break;

        case DUID::TDU:
        case DUID::TDULC:
            // is this an TDU with a grant demand?
            if (duid == DUID::TDU && m_enableControl && grantDemand) {
                // if we're non-dedicated control, and if we're not in a listening or idle state, ignore any grant
                // demands
                if (!m_dedicatedControl && (m_rfState != RS_RF_LISTENING || m_netState != RS_NET_IDLE)) {
                    return;
                }

                // if we're non-dedicated control, and if either of the talkgroup hang timers are running, ignore the grant demand
                if (!m_dedicatedControl) {
                    if (m_rfTGHang.isRunning() && !m_rfTGHang.hasExpired()) {
                        return;
                    }

                    if (m_netTGHang.isRunning() && !m_netTGHang.hasExpired()) {
                        return;
                    }
                }

                // validate source RID
                if (!acl::AccessControl::validateSrcId(srcId)) {
                    return;
                }

                // a telephone interconnect grant demand targets the subscriber unit in dstId
                bool telInt = (lco == LCO::TEL_INT_VCH_USER) && control.isStandardMFId();
                if (telInt) {
                    if (!m_control->m_telephoneInterconnect) {
                        return;
                    }

                    // validate the target RID
                    if (!acl::AccessControl::validateSrcId(dstId)) {
                        return;
                    }
                }
                else {
                    // validate the target ID, if the target is a talkgroup
                    if (!acl::AccessControl::validateTGId(dstId)) {
                        return;
                    }
                }

                if (grantEncrypt)
                    control.setEncrypted(true); // make sure encrypted flag is set

                uint8_t serviceOptions = (control.getEmergency() ? 0x80U : 0x00U) +     // Emergency Flag
                    (control.getEncrypted() ? 0x40U : 0x00U) +                          // Encrypted Flag
                    (control.getPriority() & 0x07U);                                    // Priority

                if (m_verbose && !m_hideRemoteGrantLog) {
                    LogInfoEx(LOG_NET, P25_TSDU_STR " remote grant demand, srcId = %u, dstId = %u, unitToUnit = %u, telInt = %u, encrypted = %u", srcId, dstId, unitToUnit, telInt, grantEncrypt);
                }

                // are we denying the grant?
                if (grantDenial) {
                    if (telInt) {
                        // the telephone interconnect gateway could not complete the call for the unit
                        m_control->writeRF_TSDU_Deny(dstId, WUID_FNE, ReasonCode::DENY_TGT_UNIT_REFUSED, TSBKO::IOSP_TELE_INT_DIAL);
                    }
                    else {
                        m_control->writeRF_TSDU_Deny(srcId, dstId, ReasonCode::DENY_PTT_COLLIDE, (!unitToUnit) ? TSBKO::IOSP_GRP_VCH : TSBKO::IOSP_UU_VCH);
                    }
                    return;
                }

                if (!m_affiliations->isGranted(dstId)) {
                    // perform grant response logic
                    if (m_control->writeRF_TSDU_Grant(srcId, dstId, serviceOptions, !unitToUnit && !telInt, true, false, 0U, telInt)) {
                        m_netLastSrcId = srcId;
                        m_netLastDstId = dstId;
                    }
                }
                else if (telInt) {
                    // repeated telephone interconnect grant demands keep the call's grant alive
                    m_affiliations->touchGrant(dstId);
                }

                return;
            }

            // telephone interconnect grants are held for the whole call and only released by the TDULC that ends it
            if (m_enableControl && m_dedicatedControl && m_control->m_telIntGrants.find(dstId) != m_control->m_telIntGrants.end()) {
                if (duid == DUID::TDULC) {
                    if (m_verbose) {
                        LogInfoEx(LOG_NET, P25_TDULC_STR ", telephone interconnect call end, srcId = %u, dstId = %u", srcId, dstId);
                    }

                    m_affiliations->releaseGrant(dstId, false);
                }
            }
            // if we're a control channel and this is a TDU trying to terminate a call release the channel
            else if (duid == DUID::TDU && m_enableControl && m_dedicatedControl && m_explicitTDUGrantRelease) {
                if (srcId == 0U && dstId == 0U) {
                    LogError(LOG_NET, "P25, invalid call, srcId = %u, dstId = %u", srcId, dstId);
                    return;
                }

                if (m_affiliations->isGranted(dstId)) {
                    // validate source RID
                    if (!acl::AccessControl::validateSrcId(srcId)) {
                        return;
                    }

                    // validate the target ID, if the target is a talkgroup
                    if (!acl::AccessControl::validateTGId(dstId)) {
                        return;
                    }

                    if (m_verbose) {
                        LogInfoEx(LOG_NET, P25_TDU_STR ", srcId = %u", srcId);
                    }

                    m_affiliations->releaseGrant(dstId, false);
                }
            }

            m_voice->processNetwork(data.get(), frameLength, control, lsd, duid, frameType);
            break;

        case DUID::TSDU:
            m_control->processNetwork(data.get(), frameLength, control, lsd, duid, inbound);
            break;

        default:
            break;
        }
}

/* Helper to process loss of frame stream from modem. */

void Control::processFrameLoss(RPT_RF_LOSS_TYPE type)
{
    // resolve the type of RF frame loss into a human-readable string
    std::string typeStr;
    switch (type) {
    case RF_LOSS_TYPE_EXCEEDED_FRAME_THRESHOLD:
        typeStr = "exceeded frame loss threshold";
        break;
    case RF_LOSS_TYPE_LOSS_WATCHDOG:
        typeStr = "loss watchdog timeout";
        break;
    case RF_LOSS_TYPE_IN_CALL_CONTROL:
        typeStr = "in-call control request";
        break;
    case RF_LOSS_TYPE_TG_HANG_NOT_LISTENING:
        typeStr = "TG hang RF not listening";
        break;
    default:
        typeStr = "no loss type set BUGBUG";
        break;
    }

    if (m_rfState == RS_RF_AUDIO) {
        if (m_rssi != 0U) {
            ::ActivityLogEx(LOG_P25, true, "transmission lost, %s, %.1f seconds, BER: %.1f%%, RSSI: -%u/-%u/-%u dBm, loss count: %u",
                typeStr.c_str(), float(m_voice->m_rfFrames) / 5.56F, float(m_voice->m_rfErrs * 100U) / float(m_voice->m_rfBits), m_minRSSI, m_maxRSSI, m_aveRSSI / m_rssiCount, m_frameLossCnt);
        }
        else {
            ::ActivityLogEx(LOG_P25, true, "transmission lost, %s, %.1f seconds, BER: %.1f%%, loss count: %u",
                typeStr.c_str(), float(m_voice->m_rfFrames) / 5.56F, float(m_voice->m_rfErrs * 100U) / float(m_voice->m_rfBits), m_frameLossCnt);
        }

        LogInfoEx(LOG_RF, P25_TDU_STR ", transmission lost, %s, total frames: %d, bits: %d, undecodable LC: %d, errors: %d, BER: %.4f%%", 
            typeStr.c_str(), m_voice->m_rfFrames, m_voice->m_rfBits, m_voice->m_rfUndecodableLC, m_voice->m_rfErrs, float(m_voice->m_rfErrs * 100U) / float(m_voice->m_rfBits));

        m_affiliations->releaseGrant(m_voice->m_rfLC.getDstId(), false);
        if (!m_enableControl) {
            notifyCC_ReleaseGrant(m_voice->m_rfLC.getDstId());
        }
        m_control->writeNet_TSDU_Call_Term(m_voice->m_rfLC.getSrcId(), m_voice->m_rfLC.getDstId());

        writeRF_TDU(false);
        m_voice->m_lastDUID = DUID::TDU;
        m_voice->writeNet_TDU();

        m_rfState = RS_RF_LISTENING;
        m_rfLastDstId = 0U;
        m_rfLastSrcId = 0U;
        m_rfTGHang.stop();
        m_rfLossWatchdog.stop();

        m_rfVoiceCallTermTimeout.stop();
        m_rfCallTermSrcId = 0U;
        m_rfCallTermDstId = 0U;

        m_tailOnIdle = true;

        m_rfTimeoutTimer.stop();
        m_rfTimeout = false;
        m_txQueue.clear();

        if (m_network != nullptr)
            m_network->resetP25();
    }

    if (m_rfState == RS_RF_DATA) {
        m_rfState = RS_RF_LISTENING;
        m_rfLastDstId = 0U;
        m_rfLastSrcId = 0U;
        m_rfTGHang.stop();
        m_rfLossWatchdog.stop();

        m_tailOnIdle = true;

        m_data->resetRF();

        m_rfTimeoutTimer.stop();
        m_rfTimeout = false;
        m_txQueue.clear();
    }

    m_voice->resetRF();
    m_data->resetRF();

    // if voice on control; and CC is halted restart CC
    if (m_voiceOnControl && m_ccHalted) {
        m_ccHalted = false;
        writeRF_ControlData();
    }
}

/* Helper to keep the outbound keyed on an idle, SNDCP-permitted data channel. */

void Control::handleDataChannelKeepAlive(uint32_t ms)
{
    // never key a data channel without SNDCP support, regardless of the caller
    if (!m_sndcpSupport)
        return;

    // the permit hold runs for as long as a data permit is held
    if (!m_dataChPermitHold.isRunning())
        return;

    m_dataChPermitHold.clock(ms);
    if (m_dataChPermitHold.hasExpired()) {
        // a lost unpermit must not leave the transmitter keyed indefinitely
        LogWarning(LOG_P25, "data channel permit hold expired without a control channel release, dstId = %u", m_permittedDstId);

        m_dataChPermitHold.stop();
        m_dataChKeepAlive.stop();
        return;
    }

    // once the SU transmits on this grant it no longer needs outbound frame sync, so
    // the keep-alive ends for the rest of the grant
    if (m_rfState != RS_RF_LISTENING) {
        if (m_dataChKeepAlive.isRunning() && m_debug) {
            LogDebugEx(LOG_P25, "Control::handleDataChannelKeepAlive()", "SU transmitting, data channel keep-alive ended, dstId = %u", m_permittedDstId);
        }

        m_dataChKeepAlive.stop();
        return;
    }

    m_dataChKeepAlive.clock(ms);
    if (!m_dataChKeepAlive.isRunning() || !m_dataChKeepAlive.hasExpired())
        return;

    m_dataChKeepAlive.start();

    // only fill otherwise idle air time; network traffic in progress, and any frame
    // already queued (including PDU responses), keep the carrier up
    if (m_netState != RS_NET_IDLE)
        return;
    if (peekFrameLength() != 0U)
        return;

    // a PDU held by the native-modem pacing guard must not queue behind keep-alive
    // TDUs, and filling the guard would keep the transmitter keyed when the SU answers
    if (m_data->isRFPDUPaced())
        return;

    // a TDU carries frame sync and all-idle status symbols, advertising the
    // inbound channel as free to the SU waiting to send its packet
    writeRF_TDU(true);
}

/* Helper to process an In-Call Control message. */

void Control::processInCallCtrl(network::NET_ICC::ENUM command, uint32_t dstId)
{
    switch (command) {
    case network::NET_ICC::REJECT_TRAFFIC:
        {
            if (m_rfState == RS_RF_AUDIO && m_voice->m_rfLC.getDstId() == dstId) {
                LogWarning(LOG_P25, "network requested in-call traffic reject, dstId = %u", dstId);
                if (m_affiliations->isGranted(dstId)) {
                    uint32_t srcId = m_affiliations->getGrantedSrcId(dstId);

                    m_affiliations->releaseGrant(dstId, false);
                    if (!m_enableControl) {
                        notifyCC_ReleaseGrant(dstId);
                    }
                    m_control->writeNet_TSDU_Call_Term(srcId, dstId);

                    m_voice->m_rfLC.setSrcId(srcId);
                    m_voice->m_rfLC.setDstId(dstId);
                }

                processFrameLoss(RF_LOSS_TYPE_IN_CALL_CONTROL);

                m_rfLastDstId = 0U;
                m_rfLastSrcId = 0U;
                m_rfTGHang.stop();
                m_rfState = RS_RF_REJECTED;
            }
        }
        break;

    default:
        break;
    }
}

/* Helper to send a REST API request to the CC to release a channel grant at the end of a call. */

void Control::notifyCC_ReleaseGrant(uint32_t dstId)
{
    if (m_controlChData.address().empty()) {
        return;
    }

    if (m_controlChData.port() == 0) {
        return;
    }

    if (!m_notifyCC) {
        return;
    }

    if (m_verbose) {
        LogInfoEx(LOG_P25, "CC %s:%u, notifying CC of call termination, dstId = %u", m_controlChData.address().c_str(), m_controlChData.port(), dstId);
    }

    // callback REST API to release the granted TG on the specified control channel
    json::object req = json::object();
    req["dstId"].set<uint32_t>(dstId);

    g_RPC->req(RPC_RELEASE_P25_TG, req, [=](json::object& req, json::object& reply) {
        if (!req["status"].is<int>()) {
            ::LogError(LOG_P25, "failed to notify the CC %s:%u of the release of, dstId = %u, invalid RPC response", m_controlChData.address().c_str(), m_controlChData.port(), dstId);
            return;
        }

        int status = req["status"].get<int>();
        if (status != network::NetRPC::OK) {
            ::LogError(LOG_P25, "failed to notify the CC %s:%u of the release of, dstId = %u", m_controlChData.address().c_str(), m_controlChData.port(), dstId);
            if (req["message"].is<std::string>()) {
                std::string retMsg = req["message"].get<std::string>();
                ::LogError(LOG_P25, "RPC failed, %s", retMsg.c_str());
            }
        } 
        else
            ::LogInfoEx(LOG_P25, "CC %s:%u, released grant, dstId = %u", m_controlChData.address().c_str(), m_controlChData.port(), dstId);
    }, m_controlChData.address(), m_controlChData.port());

    m_rfLastDstId = 0U;
    m_rfLastSrcId = 0U;
    m_netLastDstId = 0U;
    m_netLastSrcId = 0U;
}

/* Helper to send a REST API request to the CC to "touch" a channel grant to refresh grant timers. */

void Control::notifyCC_TouchGrant(uint32_t dstId)
{
    if (m_controlChData.address().empty()) {
        return;
    }

    if (m_controlChData.port() == 0) {
        return;
    }

    if (!m_notifyCC) {
        return;
    }

    // callback REST API to touch the granted TG on the specified control channel
    json::object req = json::object();
    req["dstId"].set<uint32_t>(dstId);

    g_RPC->req(RPC_TOUCH_P25_TG, req, [=](json::object& req, json::object& reply) {
        if (!req["status"].is<int>()) {
            ::LogError(LOG_P25, "failed to notify the CC %s:%u of the touch of, dstId = %u, invalid RPC response", m_controlChData.address().c_str(), m_controlChData.port(), dstId);
            return;
        }

        int status = req["status"].get<int>();
        if (status != network::NetRPC::OK) {
            ::LogError(LOG_P25, "failed to notify the CC %s:%u of the touch of, dstId = %u", m_controlChData.address().c_str(), m_controlChData.port(), dstId);
            if (req["message"].is<std::string>()) {
                std::string retMsg = req["message"].get<std::string>();
                ::LogError(LOG_P25, "RPC failed, %s", retMsg.c_str());
            }
        }
        else
            ::LogInfoEx(LOG_P25, "CC %s:%u, touched grant, dstId = %u", m_controlChData.address().c_str(), m_controlChData.port(), dstId);
    }, m_controlChData.address(), m_controlChData.port());
}

/* Helper to write control channel frame data. */

bool Control::writeRF_ControlData()
{
    if (!m_enableControl)
        return false;

    if (m_ccFrameCnt == 254U) {
        m_ccFrameCnt = 0U;
    }

    // don't add any frames if the queue is full
    uint8_t len = (P25_TSDU_TRIPLE_FRAME_LENGTH_BYTES * 2U) + 2U;
    uint32_t space = m_txQueue.freeSpace();
    if (space < (len + 1U)) {
        return false;
    }

    const uint8_t maxSeq = 9U;
    if (m_ccSeq == maxSeq) {
        m_ccSeq = 0U;
    }

    if (!m_dedicatedControl || m_voiceOnControl) {
        if (m_netState != RS_NET_IDLE && m_rfState != RS_RF_LISTENING) {
            return false;
        }
    }

    m_control->writeRF_ControlData(m_ccFrameCnt, m_ccSeq, true);

    m_ccSeq++;
    if (m_ccSeq == maxSeq) {
        m_ccFrameCnt++;
    }

    return true;
}

/* Helper to write end of control channel frame data. */

bool Control::writeRF_ControlEnd()
{
    if (!m_enableControl)
        return false;

    m_txQueue.clear();
    m_ccPacketInterval.stop();
    m_adjSiteUpdate.stop();

    if (m_netState == RS_NET_IDLE && m_rfState == RS_RF_LISTENING) {
        for (uint32_t i = 0; i < TSBK_PCH_CCH_CNT; i++) {
            m_control->queueRF_TSBK_Ctrl(TSBKO::OSP_MOT_PSH_CCH);
        }

        writeRF_Nulls();
        return true;
    }

    return false;
}

/* Helper to write data nulls. */

void Control::writeRF_Nulls()
{
    const uint8_t NULLS_LENGTH_BYTES = 25U;

    // write null bits (0x00)
    uint8_t data[NULLS_LENGTH_BYTES + 2U];
    ::memset(data + 2U, 0x00U, NULLS_LENGTH_BYTES);

    data[0U] = modem::TAG_EOT;
    data[1U] = 0x00U;

    addFrame(data, NULLS_LENGTH_BYTES + 2U);
}

/* Helper to write TDU preamble packet burst. */

void Control::writeRF_Preamble(uint32_t preambleCount, bool force)
{
    if (!m_duplex && !force)
        return;

    if (m_isModemDFSI)
        return;

    if (preambleCount == 0) {
        preambleCount = m_tduPreambleCount;
    }

    if (!force) {
        if (m_modem->hasTX() || m_tduPreambleCount == 0U) {
            return;
        }

        if (m_ccRunning) {
            return;
        }
    }

    if (m_tduPreambleCount > MAX_PREAMBLE_TDU_CNT) {
        LogWarning(LOG_P25, "oversized TDU preamble count, reducing to maximum %u", MAX_PREAMBLE_TDU_CNT);
        preambleCount = m_tduPreambleCount = MAX_PREAMBLE_TDU_CNT;
    }

    // write TDUs if requested
    for (uint8_t i = 0U; i < preambleCount; i++) {
        writeRF_TDU(true);
    }
}

/* Helper to write a P25 TDU packet. */

void Control::writeRF_TDU(bool noNetwork, bool imm)
{
    uint8_t data[P25_TDU_FRAME_LENGTH_BYTES + 2U];
    ::memset(data + 2U, 0x00U, P25_TDU_FRAME_LENGTH_BYTES);

    // generate Sync
    Sync::addP25Sync(data + 2U);

    // generate NID
    m_nid.encode(data + 2U, DUID::TDU);

    // add status bits
    P25Utils::setStatusBitsAllIdle(data + 2U, P25_TDU_FRAME_LENGTH_BITS);

    if (!noNetwork)
        m_voice->writeNetwork(data + 2U, DUID::TDU);

    if (m_duplex) {
        data[0U] = modem::TAG_EOT;
        data[1U] = 0x00U;

        addFrame(data, P25_TDU_FRAME_LENGTH_BYTES + 2U, false, imm);
    }
}

/* (RPC Handler) Permits a TGID on a non-authoritative host. */

void Control::RPC_permittedTG(json::object& req, json::object& reply)
{
    g_RPC->defaultResponse(reply, "OK", network::NetRPC::OK);

    // validate destination ID is a integer within the JSON blob
    if (!req["dstId"].is<int>()) {
        g_RPC->defaultResponse(reply, "destination ID was not a valid integer", network::NetRPC::INVALID_ARGS);
        return;
    }

    uint32_t dstId = req["dstId"].get<uint32_t>();
    bool dataPermit = false;

    // validate destination ID is a integer within the JSON blob
    if (req["dataPermit"].is<bool>()) {
        dataPermit = (bool)req["dataPermit"].get<bool>();
    }

    bool telInt = false;
    if (req["telInt"].is<bool>()) {
        telInt = (bool)req["telInt"].get<bool>();
    }

    uint32_t srcId = 0U;
    if (req["srcId"].is<int>()) {
        srcId = req["srcId"].get<uint32_t>();
    }

    bool unitToUnit = false;
    if (req["unitToUnit"].is<bool>()) {
        unitToUnit = req["unitToUnit"].get<bool>();
    }

    // LogDebugEx(LOG_P25, "Control::RPC_permittedTG()", "callback, dstId = %u, dataPermit = %u", dstId, dataPermit);

    permittedTG(dstId, dataPermit, telInt, srcId, unitToUnit);
}

/* (RPC Handler) Active TGID list from the authoritative CC host. */

void Control::RPC_activeTG(json::object& req, json::object& reply)
{
    g_RPC->defaultResponse(reply, "OK", network::NetRPC::OK);

    if (!req["active"].is<json::array>()) {
        g_RPC->defaultResponse(reply, "\"active\" was not a valid JSON array", network::NetRPC::INVALID_ARGS);
        return;
    }
    json::array active = req["active"].get<json::array>();

    std::lock_guard<std::mutex> lock(s_activeTGLock);
    m_activeTG.clear();

    if (active.size() > 0) {
        for (auto entry : active) {
            if (!entry.is<uint32_t>()) {
                g_RPC->defaultResponse(reply, "active TG was not a valid number", network::NetRPC::INVALID_ARGS);
                continue;
            }

            uint32_t dstId = entry.get<uint32_t>();
            if (dstId != 0U) {
                ::LogInfoEx(LOG_P25, "active TG update, dstId = %u", dstId);
                m_activeTG.push_back(dstId);
            }
        }
    }
}

/* (RPC Handler) Clear active TGID list from the authoritative CC host. */

void Control::RPC_clearActiveTG(json::object& req, json::object& reply)
{
    g_RPC->defaultResponse(reply, "OK", network::NetRPC::OK);

    if (m_activeTG.size() > 0) {
        std::lock_guard<std::mutex> lock(s_activeTGLock);
        m_activeTG.clear();
    }
}

/* (RPC Handler) Releases a granted TG. */

void Control::RPC_releaseGrantTG(json::object& req, json::object& reply)
{
    if (!m_enableControl) {
        g_RPC->defaultResponse(reply, "not P25 control channel", network::NetRPC::BAD_REQUEST);
        return;
    }

    g_RPC->defaultResponse(reply, "OK", network::NetRPC::OK);

    // validate destination ID is a integer within the JSON blob
    if (!req["dstId"].is<int>()) {
        g_RPC->defaultResponse(reply, "destination ID was not a valid integer", network::NetRPC::INVALID_ARGS);
        return;
    }

    uint32_t dstId = req["dstId"].get<uint32_t>();

    if (dstId == 0U) {
        g_RPC->defaultResponse(reply, "destination ID is an illegal TGID");
        return;
    }

    // LogDebugEx(LOG_P25, "Control::RPC_releaseGrantTG()", "callback, dstId = %u", dstId);

    if (m_verbose) {
        LogInfoEx(LOG_P25, "VC request, release TG grant, dstId = %u", dstId);
    }

    releaseGrantFromVoiceChannel(dstId);
}

/* (RPC Handler) Touches a granted TG to keep a channel grant alive. */

void Control::RPC_touchGrantTG(json::object& req, json::object& reply)
{
    if (!m_enableControl) {
        g_RPC->defaultResponse(reply, "not P25 control channel");
        return;
    }

    g_RPC->defaultResponse(reply, "OK", network::NetRPC::OK);

    // validate destination ID is a integer within the JSON blob
    if (!req["dstId"].is<int>()) {
        g_RPC->defaultResponse(reply, "destination ID was not a valid integer", network::NetRPC::INVALID_ARGS);
        return;
    }

    uint32_t dstId = req["dstId"].get<uint32_t>();

    if (dstId == 0U) {
        g_RPC->defaultResponse(reply, "destination ID is an illegal TGID");
        return;
    }

    // LogDebugEx(LOG_P25, "Control::RPC_touchGrantTG()", "callback, dstId = %u", dstId);

    uint32_t grantOwner = dstId;
    if (!m_affiliations->isGranted(grantOwner)) {
        grantOwner = m_affiliations->getU2UGrantOwner(dstId);
    }

    if (m_affiliations->isGranted(grantOwner)) {
        uint32_t chNo = m_affiliations->getGrantedCh(grantOwner);
        uint32_t srcId = m_affiliations->getGrantedSrcId(grantOwner);
        ::lookups::VoiceChData voiceCh = m_affiliations->rfCh()->getRFChData(chNo);

        if (m_verbose) {
            LogInfoEx(LOG_P25, "VC %s:%u, call in progress, srcId = %u, dstId = %u, chNo = %u-%u", voiceCh.address().c_str(), voiceCh.port(), srcId, dstId, voiceCh.chId(), chNo);
        }

        m_affiliations->touchGrant(grantOwner);
    }
}

/* Handles a voice-channel request to release or retain a completed grant. */

void Control::releaseGrantFromVoiceChannel(uint32_t dstId)
{
    uint32_t grantOwner = dstId;
    if (!m_affiliations->isGranted(grantOwner)) {
        // the VC reports the current directional target, which may not be the
        // destination-key owner of the private grant
        grantOwner = m_affiliations->getU2UGrantOwner(dstId);
    }

    if (!m_affiliations->isGranted(grantOwner)) {
        return;
    }

    uint32_t chNo = m_affiliations->getGrantedCh(grantOwner);
    uint32_t srcId = m_affiliations->getGrantedSrcId(grantOwner);
    ::lookups::VoiceChData voiceCh = m_affiliations->rfCh()->getRFChData(chNo);

    if (!m_affiliations->isGroup(grantOwner)) {
        // U2U calls are message-trunked; retain the assignment for the grant
        // hang timer so the other participant can continue on the same channel
        if (m_verbose) {
            LogInfoEx(LOG_P25, "VC %s:%u, U2U grant retained for call continuation, srcId = %u, dstId = %u, chNo = %u-%u",
                voiceCh.address().c_str(), voiceCh.port(), srcId, grantOwner, voiceCh.chId(), chNo);
        }

        m_affiliations->touchGrant(grantOwner);
        return;
    }

    if (m_verbose) {
        LogInfoEx(LOG_P25, "VC %s:%u, TG grant released, srcId = %u, dstId = %u, chNo = %u-%u", voiceCh.address().c_str(), voiceCh.port(), srcId, dstId, voiceCh.chId(), chNo);
    }

    m_affiliations->releaseGrant(grantOwner, false);
}

/* Helper to retrieve LLA AM1 parameters for a given source ID. */

bool Control::getLLA_AM1_Parameters(uint32_t srcId, uint8_t* rs, uint8_t* crs, uint8_t* ks)
{
    auto it = m_llaRID.find(srcId);
    if (it != m_llaRID.end()) {
        LLAParams* params = it->second;
        if (params != nullptr) {
            if (rs != nullptr)
                ::memcpy(rs, params->rs, AUTH_KEY_LENGTH_BYTES);
            if (crs != nullptr)
                ::memcpy(crs, params->crs, AUTH_KEY_LENGTH_BYTES);
            if (ks != nullptr)
                ::memcpy(ks, params->ks, AUTH_KEY_LENGTH_BYTES);
            return true;
        }
    } else {
        LogWarning(LOG_P25, "P25, LLA key not found requesting from FNE, rsi = %u", srcId);
        m_network->writeLLAKeyReq(srcId);
    }

    return false;
}

/* Helper to clear LLA AM1 parameters for a given source ID. */

void Control::clearLLA_AM1_Parameters(uint32_t srcId)
{
    auto it = m_llaRID.find(srcId);
    if (it != m_llaRID.end()) {
        LLAParams* params = it->second;
        if (params != nullptr) {
            if (params->k != nullptr) {
                delete[] params->k;
            }

            delete[] params->rs;
            delete[] params->crs;
            delete[] params->ks;

            delete params;
        }
        m_llaRID.erase(it);

        if (m_verbose) {
            LogInfoEx(LOG_P25, "P25, cleared LLA AM1 parameters, rsi = %u", srcId);
        }
    }
}

/* Helper to process a FNE KMM LLA response. */

void Control::processLLAResponse(uint32_t srcId, p25::kmm::KeyItem* rspKi, uint8_t keyLength)
{
    using namespace p25::kmm;

    if (rspKi == nullptr)
        return;

    LogInfoEx(LOG_P25, "P25, upstream master LLA enc. key, rsi = %u", srcId);

    // initialize LLAParams structure
    LLAParams* params = new LLAParams();
    params->k = new uint8_t[AUTH_KEY_LENGTH_BYTES];
    ::memset(params->k, 0x00U, AUTH_KEY_LENGTH_BYTES);

    uint8_t keyData[P25DEF::MAX_ENC_KEY_LENGTH_BYTES];
    rspKi->getKey(keyData);
    ::memcpy(params->k, keyData, AUTH_KEY_LENGTH_BYTES);

    params->rs = new uint8_t[AUTH_KEY_LENGTH_BYTES];
    ::memset(params->rs, 0x00U, AUTH_KEY_LENGTH_BYTES);
    params->crs = new uint8_t[AUTH_KEY_LENGTH_BYTES];
    ::memset(params->crs, 0x00U, AUTH_KEY_LENGTH_BYTES);
    params->ks = new uint8_t[AUTH_KEY_LENGTH_BYTES];
    ::memset(params->ks, 0x00U, AUTH_KEY_LENGTH_BYTES);

    crypto::AES* aes = new crypto::AES(crypto::AESKeyLength::AES_128);

    // generate new RS
    uint8_t RS[AUTH_RAND_SEED_LENGTH_BYTES];
    std::uniform_int_distribution<uint32_t> dist(DVM_RAND_MIN, DVM_RAND_MAX);
    uint32_t rnd = dist(m_random);
    SET_UINT32(rnd, RS, 0U);

    rnd = dist(m_random);
    SET_UINT32(rnd, RS, 4U);

    rnd = dist(m_random);
    RS[9U] = (uint8_t)(rnd & 0xFFU);

    // expand RS to 16 bytes
    for (uint32_t i = 0; i < AUTH_RAND_SEED_LENGTH_BYTES; i++)
        params->rs[i] = RS[i];

    // complement RS
    for (uint32_t i = 0; i < AUTH_KEY_LENGTH_BYTES; i++)
        params->crs[i] = ~params->rs[i];

    // perform crypto
    uint8_t* KS = aes->encryptECB(params->rs, AUTH_KEY_LENGTH_BYTES * sizeof(uint8_t), params->k);
    ::memcpy(params->ks, KS, AUTH_KEY_LENGTH_BYTES);

    if (m_verbose) {
        LogInfoEx(LOG_P25, "P25, generated LLA AM1 parameters, rsi = %u", srcId);
    }

    // cleanup
    delete[] KS;
    delete aes;

    // store the parameters
    auto it = m_llaRID.find(srcId);
    if (it == m_llaRID.end()) {
        m_llaRID[srcId] = params;
    }
    else {
        clearLLA_AM1_Parameters(srcId);
        m_llaRID[srcId] = params;
    }

    // check if the source ID is currently awaiting registration, if so re-issue the auth demand which
    // likely deferred earlier due to missing LLA parameters
    if (std::find(m_control->m_llaDeferredAuthList.begin(), m_control->m_llaDeferredAuthList.end(), srcId) != m_control->m_llaDeferredAuthList.end()) {
        if (m_verbose) {
            LogInfoEx(LOG_P25, "P25, re-issuing deferred auth demand for rsi = %u", srcId);
        }
        
        m_control->writeRF_TSDU_Auth_Dmd(srcId);
        m_control->m_llaDeferredAuthList.erase(std::remove(m_control->m_llaDeferredAuthList.begin(), m_control->m_llaDeferredAuthList.end(), srcId), m_control->m_llaDeferredAuthList.end());
    }
}

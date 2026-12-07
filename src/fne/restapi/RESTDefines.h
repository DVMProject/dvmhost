// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital Voice Modem - Converged FNE Software
 * GPLv2 Open Source. Use is subject to license terms.
 * DO NOT ALTER OR REMOVE COPYRIGHT NOTICES OR THIS FILE HEADER.
 *
 *  Copyright (C) 2024-2026 Bryan Biedenkapp, N2PLL
 *
 */
/**
 * @defgroup fne_rest FNE REST API
 * @brief Implementation for the FNE REST API.
 * @ingroup fne
 * 
 * @file RESTDefines.h
 * @ingroup fne_rest
 */
#if !defined(__FNE_REST_DEFINES_H__)
#define __FNE_REST_DEFINES_H__

#include "fne/Defines.h"
#include "host/restapi/RESTDefines.h"

// ---------------------------------------------------------------------------
//  Constants
// ---------------------------------------------------------------------------

#define FNE_GET_PEER_QUERY              "/peer/query"
#define FNE_GET_PEER_COUNT              "/peer/count"
#define FNE_PEER_DIAGNOSTICS            "/peer/diagnostics"
#define FNE_PUT_PEER_RESET              "/peer/reset"
#define FNE_PUT_PEER_RESET_CONN         "/peer/connreset"

#define FNE_GET_RID_QUERY               "/rid/query"
#define FNE_PUT_RID_ADD                 "/rid/add"
#define FNE_PUT_RID_DELETE              "/rid/delete"
#define FNE_GET_RID_COMMIT              "/rid/commit"
#define FNE_GET_RID_ALIAS_QUERY         "/rid/alias/query"
#define FNE_PUT_RID_ALIAS_ADD           "/rid/alias/add"
#define FNE_PUT_RID_ALIAS_DELETE        "/rid/alias/delete"
#define FNE_GET_RID_ALIAS_COMMIT        "/rid/alias/commit"
#define FNE_GET_RID_OPERATION_BASE      "/rid/operation/"
#define FNE_GET_RID_OPERATION           "^/rid/operation/([0-9]+)$"
#define FNE_GET_RID_OPERATION_HISTORY   "^/rid/operation/last/([0-9]+)$"
#define FNE_GET_P25_RID_STATUS_BASE     "/p25/rid/status/"
#define FNE_GET_P25_RID_STATUS          "^/p25/rid/status/([0-9]+)$"

#define FNE_GET_TGID_QUERY              "/tg/query"
#define FNE_PUT_TGID_ADD                "/tg/add"
#define FNE_PUT_TGID_DELETE             "/tg/delete"
#define FNE_GET_TGID_COMMIT             "/tg/commit"

#define FNE_GET_PEER_LIST               "/peer/list"
#define FNE_PUT_PEER_ADD                "/peer/add"
#define FNE_PUT_PEER_DELETE             "/peer/delete"
#define FNE_GET_PEER_COMMIT             "/peer/commit"
#define FNE_PUT_PEER_NAK_PEERID         "/peer/nak/byPeerId"
#define FNE_PUT_PEER_NAK_ADDRESS        "/peer/nak/byAddress"

#define FNE_GET_ADJ_MAP_LIST            "/adjmap/list"
#define FNE_PUT_ADJ_MAP_ADD             "/adjmap/add"
#define FNE_PUT_ADJ_MAP_DELETE          "/adjmap/delete"
#define FNE_GET_ADJ_MAP_COMMIT          "/adjmap/commit"

#define FNE_GET_CRYPTO_KEYS_LIST        "/keys/list"

#define FNE_GET_FORCE_UPDATE            "/force-update"

#define FNE_GET_RELOAD_TGS              "/reload-tgs"
#define FNE_GET_RELOAD_RIDS             "/reload-rids"
#define FNE_GET_RELOAD_PEERLIST         "/reload-peers"
#define FNE_GET_RELOAD_CRYPTO           "/reload-crypto"

#define FNE_GET_STATS                   "/stats"
#define FNE_GET_HEALTH                  "/health"
#define FNE_GET_RESET_TOTAL_CALLS       "/stat-reset-total-calls"
#define FNE_GET_RESET_ACTIVE_CALLS      "/stat-reset-active-calls"
#define FNE_GET_RESET_CALL_COLLISIONS   "/stat-reset-call-collisions"
#define FNE_GET_RESET_CALL_SWITCHES     "/stat-reset-call-switches"
#define FNE_GET_UNIT_REG_LIST           "/report-unit-regs"
#define FNE_GET_AFF_LIST                "/report-affiliations"
#define FNE_GET_GRANT_LIST              "/report-grants"

#define FNE_GET_SPANNING_TREE           "/spanning-tree"

#endif // __FNE_REST_DEFINES_H__

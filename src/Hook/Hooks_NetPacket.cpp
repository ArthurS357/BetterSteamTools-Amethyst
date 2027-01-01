#include "Hooks_NetPacket.h"
#include "Hook/ManifestProbeLogic.h"
#include "Utils/SteamMetadata/ManifestCache.h"
#include "Utils/SteamMetadata/ManifestClient.h"
#include "Utils/SteamMetadata/ManifestDonor.h"
#include "Utils/SteamMetadata/ManifestDonorLogic.h"
#include "Hooks_Misc.h"
#include "Hooks_Package.h"
#include "HookMacros.h"
#include "Hook/LicenseListLogic.h"
#include "Hook/NetPacketLogic.h"
#include "Hook/PicsDiagnosticsLogic.h"
#include "Hook/AchievementsLogic.h"
#include "Hook/RichPresenceLogic.h"
#include "OSTPlatform/include/Memory.h"
#include "Steam/NetPacket.h"
#include "OSTPlatform/include/Thread.h"
#include "Utils/Config/Config.h"
#include "dllmain.h"
#include "Utils/Tickets/AppTicket.h"
#include "Utils/Tickets/LegacyCDKey.h"
#include "Utils/Tickets/EticketClient.h"
#include "Utils/Support/FnvHash.h"
#include "Utils/CloudRedirect/CloudRedirectHost.h"
#include "Utils/Achievements/LocalAchievements.h"
#include "OSTPlatform/include/SteamCredentialStore.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <future>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "steam_messages.pb.h"

// ════════════════════════════════════════════════════════════════
//  Shared infrastructure
// ════════════════════════════════════════════════════════════════
namespace {

    constexpr uint32 kMaxBodySize   = 65536;
    constexpr uint32 kMaxHdrSize    = 1024;
    constexpr uint32 kMaxPacketSize = 8 + kMaxHdrSize + kMaxBodySize;
    constexpr int    kPacketPoolSize = 8;

    // ── Incoming (RecvPkt) packet pool ─────────────────────
    uint8  g_NewBody[kMaxBodySize];
    uint32 g_cbNewBody   = 0;
    uint8  g_NewHdr[kMaxHdrSize];
    uint32 g_cbNewHdr    = 0;
    bool   g_NeedReplaceBody = false;
    bool   g_NeedReplaceHdr  = false;
    bool   g_ResizedInPlace = false;
    uint32 g_NewBodySize    = 0;
    uint8  g_RecvPacketPool[kPacketPoolSize][kMaxPacketSize];
    int    g_RecvPacketPoolIdx = 0;

    // ── Outgoing (BBuildAndAsyncSendFrame) — same pattern ───────
    uint8  g_SendNewBody[kMaxBodySize];
    uint32 g_cbSendNewBody = 0;
    bool   g_NeedReplaceSend = false;
    bool   g_SuppressSend    = false;   // drop the outbound frame entirely (cloud RPC answered locally)
    uint8  g_SendPacketPool[kPacketPoolSize][kMaxPacketSize];
    int    g_SendPacketPoolIdx = 0;

    // ── EMsg -> name lookup  ─────────────────────────
    RESOLVE_FUNC(PchMsgNameFromEMsg, char*, EMsg eMsg);
    inline const char* MsgName(EMsg eMsg) {
        if (oPchMsgNameFromEMsg) return oPchMsgNameFromEMsg(eMsg);
        return "?";
    }


    // ── Packet layout ──────────────────────────────────────────
    using NetPacketLogic::UnpackRaw;   // Hook/NetPacketLogic.h (unit-tested)

    // ── Incoming: replace header and/or body (ring-buffer pool) ──
    inline void ReplaceRecvPacket(CNetPacket* p,
                                  const uint8* pNewHdr, uint32 cbNewHdr,
                                  const uint8* pNewBody, uint32 cbNewBody)
    {
        uint32 newSize = sizeof(MsgHdr) + cbNewHdr + cbNewBody;
        if (newSize > sizeof(g_RecvPacketPool[0])) return;

        uint8* buf = g_RecvPacketPool[g_RecvPacketPoolIdx];
        const MsgHdr* orig = reinterpret_cast<const MsgHdr*>(NetPkt::Data(p));
        MsgHdr* out = reinterpret_cast<MsgHdr*>(buf);
        out->eMsg         = orig->eMsg;
        out->headerLength = cbNewHdr;
        memcpy(buf + sizeof(MsgHdr), pNewHdr, cbNewHdr);
        if (cbNewBody)
            memcpy(buf + sizeof(MsgHdr) + cbNewHdr, pNewBody, cbNewBody);
        NetPkt::Data(p) = buf;
        NetPkt::Size(p) = newSize;

        g_RecvPacketPoolIdx = (g_RecvPacketPoolIdx + 1) % kPacketPoolSize;
    }

    // ── Outgoing: assemble modified packet (ring-buffer pool) ────
    inline uint8* ReplaceSendPacket(const uint8* pubData,
                                    uint32 cbHdr, const uint8* pHdr,
                                    const uint8* pNewBody, uint32 cbNewBody,
                                    uint32* pNewSize)
    {
        *pNewSize = sizeof(MsgHdr) + cbHdr + cbNewBody;
        if (*pNewSize > sizeof(g_SendPacketPool[0])) return nullptr;

        uint8* buf = g_SendPacketPool[g_SendPacketPoolIdx];
        const MsgHdr* orig = reinterpret_cast<const MsgHdr*>(pubData);
        MsgHdr* out = reinterpret_cast<MsgHdr*>(buf);
        out->eMsg         = orig->eMsg;
        out->headerLength = cbHdr;
        memcpy(buf + sizeof(MsgHdr), pHdr, cbHdr);
        memcpy(buf + sizeof(MsgHdr) + cbHdr, pNewBody, cbNewBody);
        g_SendPacketPoolIdx = (g_SendPacketPoolIdx + 1) % kPacketPoolSize;
        return buf;
    }

    // ── Hash constants for target_job_name dispatch ─────────────
    // FamilyGroupsClient.NotifyRunningApps#1 and eMsg 9406
    // (SharedLibraryStopPlaying) are deliberately NOT dispatched (v1.3.6).
    // Steam enforces Family Sharing server-side; swallowing those messages
    // client-side can get the session logged out. Do not re-add a handler.
    constexpr uint32 HASH_JOB_GetUserStats = Fnv1aHash("Player.GetUserStats#1");
    constexpr uint32 HASH_JOB_GetManifestRequestCode = Fnv1aHash("ContentServerDirectory.GetManifestRequestCode#1");
    constexpr uint32 HASH_JOB_GetGameAchievements = Fnv1aHash("Player.GetGameAchievements#1");
    constexpr uint32 HASH_JOB_GetUserAchievements = Fnv1aHash("Player.GetUserAchievements#1");

} // anonymous namespace


// ════════════════════════════════════════════════════════════════
//  Hooks_NetPacket_AccessToken
//
//  Outgoing: CMsgClientPICSProductInfoRequest (eMsg 8903)
// ════════════════════════════════════════════════════════════════
namespace Hooks_NetPacket_AccessToken {

#ifdef OPENSTEAMTOOL_LOGGING_ENABLED
    // Diagnostics only (Debug builds): whether the last request that asked for a lua app
    // carried an access token, so the reply can be read against it. Written by the send hook,
    // read by the recv hook, which run on different threads. Bounded by the number of lua apps.
    namespace {
        std::mutex g_sentMutex;
        std::unordered_map<AppId_t, bool> g_sentHadToken;

        void RecordSent(const CMsgClientPICSProductInfoRequest& req) {
            std::vector<std::pair<AppId_t, bool>> luaApps;
            for (const auto& app : req.apps())
                if (LuaConfig::HasDepot(app.appid()))
                    luaApps.emplace_back(app.appid(), app.access_token() != 0);
            std::lock_guard<std::mutex> lock(g_sentMutex);
            for (const auto& [id, hadToken] : luaApps) g_sentHadToken[id] = hadToken;
        }

        bool SentHadToken(AppId_t id) {
            std::lock_guard<std::mutex> lock(g_sentMutex);
            const auto it = g_sentHadToken.find(id);
            return it != g_sentHadToken.end() && it->second;
        }
    }
#endif

    // CMsgClientPICSProductInfoResponse (8904): observation only, never changes the reply.
    // Debug builds only; Release does not even parse it.
    void HandleRecvProductInfo(const uint8* pBody, uint32 cbBody)
    {
#ifdef OPENSTEAMTOOL_LOGGING_ENABLED
        CMsgClientPICSProductInfoResponse resp;
        if (!resp.ParseFromArray(pBody, cbBody)) {
            LOG_PICS_WARN("CMsgClientPICSProductInfoResponse: failed to parse ({} bytes)", cbBody);
            return;
        }

        size_t missingToken = 0, luaApps = 0, luaEmpty = 0, totalBuffer = 0;
        for (const auto& app : resp.apps()) {
            totalBuffer += app.buffer().size();
            if (app.missing_token()) ++missingToken;

            PicsDiagnosticsLogic::AppSummary s;
            s.appId        = app.appid();
            s.luaApp       = LuaConfig::HasDepot(app.appid());
            s.missingToken = app.missing_token();
            s.metaOnly     = resp.meta_data_only();
            s.bufferBytes  = app.buffer().size();
            if (!s.luaApp) continue;

            ++luaApps;
            s.tokenSent = SentHadToken(app.appid());
            s.depots    = PicsDiagnosticsLogic::CountAppInfoDepots(app.buffer());
            LOG_PICS_TRACE("PICS reply app={} token_sent={} missing_token={} meta_only={} only_public={} "
                           "change={} buffer={}B depots={}",
                           s.appId, s.tokenSent, s.missingToken, s.metaOnly, app.only_public(),
                           app.change_number(), s.bufferBytes,
                           s.depots ? std::to_string(*s.depots) : std::string("n/a"));
            if (PicsDiagnosticsLogic::LuaAppCameBackEmpty(s)) {
                ++luaEmpty;
                LOG_PICS_WARN("PICS: lua app {} came back without its appinfo (token_sent={} missing_token={} "
                              "meta_only={} buffer={}B). Check that its .lua has addtoken.",
                              s.appId, s.tokenSent, s.missingToken, s.metaOnly, s.bufferBytes);
            }
        }
        // unknown_appids is only counted (in the summary below): Steam asks for the depot and DLC
        // ids that package 0 lists as if they were apps, and the server does not know those.

        LOG_PICS_DEBUG("CMsgClientPICSProductInfoResponse: apps={} unknown={} missing_token={} lua_apps={} "
                       "lua_empty={} buffers={}B pending={} meta_only={} http_host={}",
                       resp.apps_size(), resp.unknown_appids_size(), missingToken, luaApps, luaEmpty,
                       totalBuffer, resp.response_pending(), resp.meta_data_only(),
                       resp.has_http_host() ? resp.http_host() : std::string("-"));
#else
        (void)pBody; (void)cbBody;
#endif
    }

    // CMsgClientPICSAccessTokenResponse (8906): which apps the server granted a token for and
    // which it denied. Observation only, Debug builds only.
    void HandleRecvAccessTokens(const uint8* pBody, uint32 cbBody)
    {
#ifdef OPENSTEAMTOOL_LOGGING_ENABLED
        CMsgClientPICSAccessTokenResponse resp;
        if (!resp.ParseFromArray(pBody, cbBody)) {
            LOG_PICS_WARN("CMsgClientPICSAccessTokenResponse: failed to parse ({} bytes)", cbBody);
            return;
        }
        for (const auto& t : resp.app_access_tokens())
            if (LuaConfig::HasDepot(t.appid()))
                LOG_PICS_TRACE("PICS token reply: lua app {} granted a token", t.appid());
        for (const uint32 id : resp.app_denied_tokens())
            if (LuaConfig::HasDepot(id))
                LOG_PICS_WARN("PICS token reply: lua app {} was DENIED a token", id);
        LOG_PICS_DEBUG("CMsgClientPICSAccessTokenResponse: granted={} denied={}",
                       resp.app_access_tokens_size(), resp.app_denied_tokens_size());
#else
        (void)pBody; (void)cbBody;
#endif
    }

    bool HandleSend(const uint8* pBody, uint32 cbBody)
    {
        CMsgClientPICSProductInfoRequest req;
        if (!req.ParseFromArray(pBody, cbBody)) {
            LOG_PICS_WARN("Failed to ParseFromArray CMsgClientPICSProductInfoRequest");
            return false;
        }
        LOG_PICS_DEBUG("CMsgClientPICSProductInfoRequest original body: apps={} packages={} bytes={}",
                       req.apps_size(), req.packages_size(), cbBody);

        bool needsPatch = false;
        for (const auto& app : req.apps()) {
            if (LuaConfig::HasDepot(app.appid()) && LuaConfig::GetAccessToken(app.appid())) {
                needsPatch = true;
                LOG_PICS_DEBUG("CMsgClientPICSProductInfoRequest: found appid {} with access_token, need patching", app.appid());
                break;
            }
        }
        if (!needsPatch) {
            LOG_PICS_TRACE("CMsgClientPICSProductInfoRequest: no apps need token injection, skip");
#ifdef OPENSTEAMTOOL_LOGGING_ENABLED
            RecordSent(req);
#endif
            return false;
        }

        int injected = 0, noToken = 0, notAddAppId = 0;
        for (auto& app : *req.mutable_apps()) {
            if (LuaConfig::HasDepot(app.appid())) {
                uint64_t token = LuaConfig::GetAccessToken(app.appid());
                if (token) {
                    LOG_PICS_DEBUG("CMsgClientPICSProductInfoRequest: inject appid={} (request {} a token)",
                                   app.appid(), app.has_access_token() ? "had" : "lacked");
                    app.set_access_token(token);
                    ++injected;
                } else {
                    LOG_PICS_WARN("CMsgClientPICSProductInfoRequest: skip appid={}: in depot, no token configured", app.appid());
                    ++noToken;
                }
            } else {
                ++notAddAppId;
            }
        }
        LOG_PICS_DEBUG("CMsgClientPICSProductInfoRequest: injected={} no_token={} not_in_add_appid={} total={}",
                   injected, noToken, notAddAppId, req.apps_size());

        g_cbSendNewBody = static_cast<uint32>(req.ByteSizeLong());
        if (g_cbSendNewBody > kMaxBodySize) {
            LOG_PICS_WARN("CMsgClientPICSProductInfoRequest: encoded size {} exceeds buffer", g_cbSendNewBody);
            return false;
        }
        if (!req.SerializeToArray(g_SendNewBody, kMaxBodySize)) {
            LOG_PICS_WARN("CMsgClientPICSProductInfoRequest: Failed to encode modified request");
            return false;
        }

        LOG_PICS_DEBUG("CMsgClientPICSProductInfoRequest: modified body: apps={} bytes={}",
                       req.apps_size(), g_cbSendNewBody);
#ifdef OPENSTEAMTOOL_LOGGING_ENABLED
        RecordSent(req);
#endif
        return true;
    }

} // namespace Hooks_NetPacket_AccessToken


// ════════════════════════════════════════════════════════════════
//  Hooks_NetPacket_UserStats
//
//  Outgoing: CPlayer_GetUserStats_Request  (eMsg 151 -> target: Player.GetUserStats#1)
//            CMsgClientGetUserStats        (eMsg 818)
//  Incoming: CPlayer_GetUserStats_Response (eMsg 147 ← target: Player.GetUserStats#1)
//            CMsgClientGetUserStatsResponse(eMsg 819)
// ════════════════════════════════════════════════════════════════
namespace Hooks_NetPacket_UserStats {

    // jobid_source -> appid mapping (eMsg 151 request -> eMsg 147 response).
    // Written by the send hook, read and erased by the RecvPkt hook, which run
    // on different threads: every access to this map (and to g_UserAchJobs
    // below) takes g_JobMutex.
    std::unordered_map<uint64, AppId_t> g_JobIdToAppId;
    std::mutex g_JobMutex;

    // ── Send: CPlayer_GetUserStats_Request (eMsg 151) ──────────
    bool HandleSend_GetUserStats(const uint8* pBody, uint32 cbBody,
                                 const uint8* pHdr, uint32 cbHdr)
    {

        CPlayer_GetUserStats_Request req;
        if (!req.ParseFromArray(pBody, cbBody)) {
            LOG_ACHIEVEMENT_WARN("Player::GetUserStats request: failed to ParseFromArray");
            return false;
        }
        if (!req.has_appid()) {
            LOG_ACHIEVEMENT_WARN("Player::GetUserStats request: missing appid");
            return false;
        }

        LOG_ACHIEVEMENT_DEBUG("Player::GetUserStats request: original body:\n{}", req.DebugString());
        
        AppId_t appId = req.appid();

        if (!LuaConfig::HasDepot(appId)) {
            LOG_ACHIEVEMENT_WARN("Player::GetUserStats request: appid={} is not in addappid", appId);
            return false;
        }
        // A request with a cached sha_schema is spoofed too; only the steamid changes.

        // Save jobid_source -> appid for the response handler
        CMsgProtoBufHeader hdr;
        if (hdr.ParseFromArray(pHdr, cbHdr) && hdr.has_jobid_source()) {
            uint64 jobId = hdr.jobid_source();
            {
                std::lock_guard lk(g_JobMutex);
                g_JobIdToAppId[jobId] = appId;
            }
            LOG_ACHIEVEMENT_DEBUG("Player::GetUserStats request: stored jobid={} -> appid={}", jobId, appId);
        }

        uint64_t newSteamId = LuaConfig::GetStatSteamId(appId);
        req.set_steamid(newSteamId);

        g_cbSendNewBody = static_cast<uint32>(req.ByteSizeLong());
        if (!req.SerializeToArray(g_SendNewBody, kMaxBodySize)) {
            LOG_ACHIEVEMENT_WARN("Player::GetUserStats request: failed to encode");
            return false;
        }

        LOG_ACHIEVEMENT_DEBUG("Player::GetUserStats request: modified body:\n{}", req.DebugString());
        return true;
    }

    // ── Recv: CPlayer_GetUserStats_Response (eMsg 147) ─────────
    //     Managed apps only. Header: set eresult=OK.  Body: strip stats (field 4).
    void HandleRecv_GetUserStatsResponse(const uint8* pHdr, uint32 cbHdr,
                                    const uint8* pBody, uint32 cbBody)
    {
        // Header: set eresult=OK
        CMsgProtoBufHeader hdrMsg;
        if (!hdrMsg.ParseFromArray(pHdr, cbHdr)){
            LOG_ACHIEVEMENT_WARN("Player::GetUserStats response: failed to ParseFromArray original header");
            return;
        }
        // Never DebugString() a CMsgProtoBufHeader: it carries wg_token / webui_auth_key.
        LOG_ACHIEVEMENT_DEBUG("Player::GetUserStats response: original header: eresult={} jobid_target={}",
                              hdrMsg.eresult(), hdrMsg.jobid_target());

        // Look up appid via jobid_target -> jobid_source match
        AppId_t appId = 0;
        bool hasAppId = false;
        if (hdrMsg.has_jobid_target()) {
            uint64 jobId = hdrMsg.jobid_target();
            std::lock_guard lk(g_JobMutex);
            auto it = g_JobIdToAppId.find(jobId);
            if (it != g_JobIdToAppId.end()) {
                appId = it->second;
                hasAppId = true;
                LOG_ACHIEVEMENT_DEBUG("Player::GetUserStats response: matched jobid={} -> appid={}", jobId, appId);
                g_JobIdToAppId.erase(it);
            }
        }

        // Header and body change only for a matched appid that is in our config.
        CPlayer_GetUserStats_Response resp;
        if (!resp.ParseFromArray(pBody, cbBody)){
            LOG_ACHIEVEMENT_WARN("Player::GetUserStats response: failed to ParseFromArray original response");
            return;
        }
        LOG_ACHIEVEMENT_DEBUG("Player::GetUserStats response: original body:\n{}", resp.DebugString());

        if (!NetPacketLogic::RewriteUserStats(hasAppId && LuaConfig::HasDepot(appId), hdrMsg, resp)) {
            LOG_ACHIEVEMENT_DEBUG("Player::GetUserStats response: no appid match, passing through");
            return;
        }

        g_cbNewHdr = static_cast<uint32>(hdrMsg.ByteSizeLong());
        if (g_cbNewHdr > kMaxHdrSize || !hdrMsg.SerializeToArray(g_NewHdr, kMaxHdrSize))
            return;
        LOG_ACHIEVEMENT_DEBUG("Player::GetUserStats response: modified header: eresult={} jobid_target={}",
                              hdrMsg.eresult(), hdrMsg.jobid_target());
        g_NeedReplaceHdr = true;

        g_NewBodySize = static_cast<uint32>(resp.ByteSizeLong());
        if (!resp.SerializeToArray(const_cast<uint8*>(pBody), cbBody)){
            LOG_ACHIEVEMENT_WARN("Player::GetUserStats response: failed to SerializeToArray modified response");
            return;
        }
        g_ResizedInPlace = true;

        LOG_ACHIEVEMENT_DEBUG("Player::GetUserStats response: modified body:\n{}", resp.DebugString());
    }

    // ── Send: CMsgClientGetUserStats (eMsg 818) ────────────────
    bool HandleSend_ClientGetUserStats(const uint8* pBody, uint32 cbBody)
    {
        CMsgClientGetUserStats req;
        if (!req.ParseFromArray(pBody, cbBody)) {
            LOG_ACHIEVEMENT_WARN("ClientGetUserStats request: failed to ParseFromArray");
            return false;
        }
        LOG_ACHIEVEMENT_DEBUG("ClientGetUserStats request: original body:\n{}", req.DebugString());

        if (!req.has_game_id()) {
            LOG_ACHIEVEMENT_WARN("ClientGetUserStats request: missing game_id");
            return false;
        }
        AppId_t appId = static_cast<AppId_t>(req.game_id());
        if (!LuaConfig::HasDepot(appId)) {
            LOG_ACHIEVEMENT_WARN("ClientGetUserStats request: appid={} is not in addappid", appId);
            return false;
        }
        if (req.schema_local_version() != -1) {
            req.set_schema_local_version(-1);
            LOG_ACHIEVEMENT_DEBUG("ClientGetUserStats request: forced schema_local_version to -1");
        }

        uint64_t newSteamId = LuaConfig::GetStatSteamId(appId);
        req.set_steam_id_for_user(newSteamId);

        g_cbSendNewBody = static_cast<uint32>(req.ByteSizeLong());
        if (!req.SerializeToArray(g_SendNewBody, kMaxBodySize)) {
            LOG_ACHIEVEMENT_WARN("ClientGetUserStats request: failed to SerializeToArray");
            return false;
        }

        LOG_ACHIEVEMENT_DEBUG("ClientGetUserStats request: modified body:\n{}", req.DebugString());
        return true;
    }

    // ── Recv: CMsgClientGetUserStatsResponse (eMsg 819) ────────
    //     Clear donor stats, overlay CR achievements, patch eresult->OK.
    bool HandleRecv_ClientGetUserStatsResponse(const uint8* pBody, uint32 cbBody)
    {
        CMsgClientGetUserStatsResponse resp;
        if (!resp.ParseFromArray(pBody, cbBody))
            return false;
        LOG_ACHIEVEMENT_DEBUG("ClientGetUserStats response: original body:\n{}", resp.DebugString());
        if(!resp.has_game_id() || !LuaConfig::HasDepot(static_cast<AppId_t>(resp.game_id()))) {
            LOG_ACHIEVEMENT_DEBUG("ClientGetUserStats response: no modification needed");
            return false;
        }
        resp.clear_stats();
        resp.clear_achievement_blocks();
        resp.set_eresult(1);  // k_EResultOK

        // Overlay CR's cloud-synced achievement state
        const auto appId = static_cast<uint32_t>(resp.game_id());
        CloudRedirectHost::AchievementBlock blocks[64];
        uint32_t n = CloudRedirectHost::GetAchievements(appId, blocks, 64);
        if (n > 0) {
            uint32_t crc = 0;
            for (uint32_t i = 0; i < n; i++) {
                auto* s = resp.add_stats();
                s->set_stat_id(blocks[i].statId);
                s->set_stat_value(blocks[i].bits);
                auto* ab = resp.add_achievement_blocks();
                ab->set_achievement_id(blocks[i].statId);
                for (uint32_t bit = 0; bit < 32; bit++)
                    ab->add_unlock_time(blocks[i].unlockTimes[bit]);
                crc ^= blocks[i].bits ^ blocks[i].statId;
            }
            resp.set_crc_stats(crc);
            LOG_ACHIEVEMENT_DEBUG("ClientGetUserStats response: injected {} CR achievement blocks for app {}", n, appId);
        } else {
            LOG_ACHIEVEMENT_DEBUG("ClientGetUserStats response: cleared stats/achievements (no CR data for app {})", appId);
        }

        auto newSize = resp.ByteSizeLong();
        if (newSize > sizeof(g_NewBody)) {
            LOG_ACHIEVEMENT_WARN("ClientGetUserStats response: modified message too large ({} bytes)", newSize);
            return false;
        }
        if (!resp.SerializeToArray(g_NewBody, sizeof(g_NewBody)))
            return false;

        g_cbNewBody = static_cast<uint32>(newSize);
        g_NeedReplaceBody = true;
        LOG_ACHIEVEMENT_DEBUG("ClientGetUserStats response: modified body:\n{}", resp.DebugString());
        return true;
    }


    // ══ New "groups" achievement path ══════════════════════════
    //  Player.GetGameAchievements#1  (schema: groups + internal_key/name)
    //  Player.GetUserAchievements#1  (per-user unlock state; blank for unowned)
    // The client UI reads unlock state from the user reply, not local stats, so
    // for lua games we rebuild it SLS-style: every schema achievement under its
    // internal_key with unlock/progress from the local .bin (LocalAchievements),
    // force eresult=OK, and mark every group achievable.

    // jobid_source -> request context for in-flight GetUserAchievements calls
    // (guarded by g_JobMutex). acct is the logged-in account when the request
    // was for that account, else 0: the local stats .bin only describes the
    // logged-in user, so anyone else's page (a friend's) keeps Valve's reply.
    struct UserAchJob { AppId_t appId; AccountID_t acct; };
    std::unordered_map<uint64, UserAchJob> g_UserAchJobs;

    // appid -> group ids, and appid -> [ (internal_key, internal_name) ],
    // captured from the GetGameAchievements schema so the GetUserAchievements
    // reply can mark each group achievable and emit each achievement under its
    // internal_key with the local unlock state looked up by name. In-memory
    // only, so after a Steam start the first user reply usually beats it --
    // see g_HeldUserAch. Guarded by g_AchMutex (see below).
    std::unordered_map<AppId_t, std::vector<uint32>> g_GameAchGroups;
    std::unordered_map<AppId_t, std::vector<std::pair<uint32, std::string>>> g_GameAchSchema;

    // GetUserAchievements replies that arrived before their app's schema
    // (SLS's choke-and-queue). We keep the real header+body, pass the client a
    // copy aimed at a job nobody waits on (so it is dropped and the real job
    // stays pending), then deliver the rebuilt reply once the schema lands.
    // Normally touched only from the RecvPkt hook, but that single-thread
    // assumption is not enforced anywhere, so g_AchMutex guards g_GameAchGroups,
    // g_GameAchSchema, g_HeldUserAch and g_UserAchPending. Lock rules: never held
    // together with g_JobMutex (job lookups finish first), and never held across
    // the invokeOriginal call in DrainAchievements (it re-enters Steam's recv path).
    // FillUserAchievements / QueueHeldUserAch expect the caller to hold it.
    std::mutex g_AchMutex;
    struct HeldUserAch {
        AppId_t     appId;
        AccountID_t acct;
        std::string hdr;    // serialized CMsgProtoBufHeader, eresult already OK
        std::string body;   // Valve's original CPlayer_GetUserAchievements_Response
        std::chrono::steady_clock::time_point at;
    };
    std::vector<HeldUserAch>       g_HeldUserAch;
    std::deque<std::vector<uint8>> g_UserAchPending;   // ready-to-deliver 147 frames

    constexpr uint64 kDroppedJobId = 1;   // never allocated by CJobMgr
    // The hold policy (kHoldTimeout: release a held reply as-is if its schema
    // never shows; kMaxHeldUserAch: bound what we keep alive) and every
    // hold/rebuild/skip decision below live in Hook/AchievementsLogic.h.

    AccountID_t ActiveAccountId() {
        uint32_t id = 0;
        std::wstring universe;
        return OSTPlatform::SteamCredentialStore::GetActiveUser(id, universe)
                   == OSTPlatform::SteamCredentialStore::Status::Ok ? id : 0;
    }

    // Fill resp from the cached schema + local stats. Mirrors SLS field-for-field:
    // unlocked/unlock_time only when unlocked, progress_float always (the UI
    // reads it; leaving it unset blanks the page). False if no schema cached.
    bool FillUserAchievements(AppId_t appId, AccountID_t acct,
                              CPlayer_GetUserAchievements_Response& resp, size_t& nUnlocked)
    {
        auto si = g_GameAchSchema.find(appId);
        if (si == g_GameAchSchema.end()) return false;

        const auto local = LocalAchievements::Read(appId, acct);

        resp.clear_achievements();
        resp.clear_groups();
        nUnlocked = 0;
        for (const auto& [key, name] : si->second) {
            auto* a = resp.add_achievements();
            a->set_internal_key(key);
            auto li = local.find(name);
            const bool found = li != local.end();
            if (found && li->second.unlocked) {
                a->set_unlocked(true);
                a->set_unlock_time(li->second.unlockTime);
                ++nUnlocked;
            }
            a->set_progress_float(found ? li->second.progress : 0.0f);
        }
        if (auto gi = g_GameAchGroups.find(appId); gi != g_GameAchGroups.end()) {
            for (uint32 gid : gi->second) {
                auto* g = resp.add_groups();
                g->set_groupid(gid);
                g->set_is_achievable(true);
            }
        }
        return true;
    }

    // Rebuild a held reply (or pass Valve's as-is if there's still no schema)
    // and queue it as a full 147 frame for DrainAchievements.
    void QueueHeldUserAch(const HeldUserAch& h)
    {
        CPlayer_GetUserAchievements_Response resp;
        if (!resp.ParseFromString(h.body)) {
            LOG_ACHIEVEMENT_WARN("GetUserAchievements: app={} held body no longer parses, dropped", h.appId);
            return;
        }
        size_t nUnlocked = 0;
        const bool filled = FillUserAchievements(h.appId, h.acct, resp, nUnlocked);
        const std::string body = resp.SerializeAsString();

        const uint32 cbHdr = static_cast<uint32>(h.hdr.size());
        const uint32 cbBody = static_cast<uint32>(body.size());
        const uint32 total = sizeof(MsgHdr) + cbHdr + cbBody;
        if (cbHdr > kMaxHdrSize || cbBody > kMaxBodySize || total > kMaxPacketSize) {
            LOG_ACHIEVEMENT_WARN("GetUserAchievements: app={} rebuilt reply too large ({} bytes), dropped",
                                 h.appId, total);
            return;
        }
        std::vector<uint8> pkt(total);
        MsgHdr mhdr{};
        mhdr.eMsg = static_cast<EMsg>(
            static_cast<uint32>(k_EMsgServiceMethodResponse) | kMsgHdrProtoFlag);
        mhdr.headerLength = cbHdr;
        memcpy(pkt.data(), &mhdr, sizeof(mhdr));
        memcpy(pkt.data() + sizeof(MsgHdr), h.hdr.data(), cbHdr);
        memcpy(pkt.data() + sizeof(MsgHdr) + cbHdr, body.data(), cbBody);
        g_UserAchPending.push_back(std::move(pkt));

        if (filled)
            LOG_ACHIEVEMENT_INFO("GetUserAchievements: app={} queued held reply, {}/{} achievements unlocked",
                                 h.appId, nUnlocked, resp.achievements_size());
        else
            LOG_ACHIEVEMENT_WARN("GetUserAchievements: app={} schema never arrived, released reply as-is",
                                 h.appId);
    }

    // ── Send: map jobid_source -> appid (lua games only) ──
    void HandleSend_GetGameAchievements(const uint8* pBody, uint32 cbBody,
                                        const uint8* pHdr, uint32 cbHdr)
    {
        CPlayer_GetGameAchievements_Request req;
        if (!req.ParseFromArray(pBody, cbBody) || !req.has_appid()) return;
        const AppId_t appId = req.appid();
        if (!LuaConfig::HasDepot(appId)) return;
        CMsgProtoBufHeader hdr;
        if (hdr.ParseFromArray(pHdr, cbHdr) && hdr.has_jobid_source()) {
            {
                std::lock_guard lk(g_JobMutex);
                g_JobIdToAppId[hdr.jobid_source()] = appId;
            }
            LOG_ACHIEVEMENT_DEBUG("GetGameAchievements send: jobid={} -> appid={}", hdr.jobid_source(), appId);
        }
    }

    void HandleSend_GetUserAchievements(const uint8* pBody, uint32 cbBody,
                                        const uint8* pHdr, uint32 cbHdr)
    {
        CPlayer_GetUserAchievements_Request req;
        if (!req.ParseFromArray(pBody, cbBody) || !req.has_appid()) return;
        const AppId_t appId = req.appid();
        if (!LuaConfig::HasDepot(appId)) return;
        CMsgProtoBufHeader hdr;
        if (!hdr.ParseFromArray(pHdr, cbHdr) || !hdr.has_jobid_source()) return;

        // Rebuild only the logged-in user's own page (a request without a
        // steamid is the client asking about itself).
        const AccountID_t self = ActiveAccountId();
        const AccountID_t target =
            AchievementsLogic::RequestedAccount(req.has_steamid(), req.steamid(), self);
        const AccountID_t acct = AchievementsLogic::ShouldSkipReconstruction(target, self) ? 0 : self;
        {
            std::lock_guard lk(g_JobMutex);
            g_UserAchJobs[hdr.jobid_source()] = UserAchJob{appId, acct};
        }
        LOG_ACHIEVEMENT_DEBUG("GetUserAchievements send: jobid={} -> appid={} ({})",
                              hdr.jobid_source(), appId, acct ? "own account" : "other account, passthrough");
    }

    // ── Recv: GetGameAchievements response -> capture schema, pass through ──
    void HandleRecv_GetGameAchievementsResponse(const uint8* pHdr, uint32 cbHdr,
                                                const uint8* pBody, uint32 cbBody)
    {
        CMsgProtoBufHeader hdr;
        if (!hdr.ParseFromArray(pHdr, cbHdr) || !hdr.has_jobid_target()) return;
        AppId_t appId = 0;
        {
            std::lock_guard lk(g_JobMutex);
            auto it = g_JobIdToAppId.find(hdr.jobid_target());
            if (it == g_JobIdToAppId.end()) return;
            appId = it->second;
            g_JobIdToAppId.erase(it);
        }

        CPlayer_GetGameAchievements_Response resp;
        if (!resp.ParseFromArray(pBody, cbBody)) return;
        std::vector<uint32> groups;
        groups.reserve(static_cast<size_t>(resp.groups_size()));
        for (const auto& g : resp.groups())
            if (g.has_groupid()) groups.push_back(g.groupid());

        // Capture (internal_key, internal_name) so the user reply can emit each
        // achievement under its key with unlock state resolved by name.
        std::vector<std::pair<uint32, std::string>> schema;
        schema.reserve(static_cast<size_t>(resp.achievements_size()));
        for (const auto& a : resp.achievements())
            if (a.has_internal_key() && a.has_internal_name())
                schema.emplace_back(a.internal_key(), a.internal_name());

        std::lock_guard ach(g_AchMutex);

        // A hash_only reply carries no achievements; don't let it wipe a good cache.
        if (AchievementsLogic::ShouldKeepCachedSchema(schema.size(), g_GameAchSchema.count(appId) != 0)) {
            LOG_ACHIEVEMENT_DEBUG("GetGameAchievements recv: app={} empty reply, keeping cached schema", appId);
        } else {
            LOG_ACHIEVEMENT_DEBUG("GetGameAchievements recv: app={} stored {} group(s), {} achievement(s)",
                                  appId, groups.size(), schema.size());
            g_GameAchGroups[appId] = std::move(groups);
            g_GameAchSchema[appId] = std::move(schema);
        }

        // Release any user replies that were waiting on this schema.
        for (auto h = g_HeldUserAch.begin(); h != g_HeldUserAch.end();) {
            if (h->appId == appId) { QueueHeldUserAch(*h); h = g_HeldUserAch.erase(h); }
            else ++h;
        }
        // Pass through: Valve's public schema is correct.
    }

    // ── Recv: GetUserAchievements response -> rebuilt from schema + local stats ──
    void HandleRecv_GetUserAchievementsResponse(const uint8* pHdr, uint32 cbHdr,
                                                const uint8* pBody, uint32 cbBody)
    {
        CMsgProtoBufHeader hdr;
        if (!hdr.ParseFromArray(pHdr, cbHdr) || !hdr.has_jobid_target()) return;
        UserAchJob job{};
        {
            std::lock_guard lk(g_JobMutex);
            auto it = g_UserAchJobs.find(hdr.jobid_target());
            if (it == g_UserAchJobs.end()) return;
            job = it->second;
            g_UserAchJobs.erase(it);
        }
        // Not the logged-in user's page (or not a lua game): Valve's reply stands.
        if (!AchievementsLogic::ShouldRebuildReply(job.acct, LuaConfig::HasDepot(job.appId))) return;

        // Header: force eresult OK so the client doesn't treat the game as denied.
        hdr.set_eresult(static_cast<int32_t>(k_EResultOK));

        CPlayer_GetUserAchievements_Response resp;
        if (!resp.ParseFromArray(pBody, cbBody)) return;

        std::lock_guard ach(g_AchMutex);
        size_t nUnlocked = 0;
        const bool schemaCached = FillUserAchievements(job.appId, job.acct, resp, nUnlocked);
        if (!schemaCached) {
            if (!AchievementsLogic::ShouldHoldReply(schemaCached, g_HeldUserAch.size())) return;   // too many waiting; leave Valve's reply alone
            // Beat its schema (normal on the first page open after a Steam
            // start). Hold the real reply; aim this copy at a dead job so the
            // client drops it while the real job keeps waiting.
            g_HeldUserAch.push_back({ job.appId, job.acct, hdr.SerializeAsString(),
                                      std::string(reinterpret_cast<const char*>(pBody), cbBody),
                                      std::chrono::steady_clock::now() });
            hdr.set_jobid_target(kDroppedJobId);
            g_cbNewHdr = static_cast<uint32>(hdr.ByteSizeLong());
            if (g_cbNewHdr > kMaxHdrSize || !hdr.SerializeToArray(g_NewHdr, kMaxHdrSize)) {
                g_HeldUserAch.pop_back();   // can't choke it; let it through untouched
                return;
            }
            g_NeedReplaceHdr = true;
            LOG_ACHIEVEMENT_INFO("GetUserAchievements recv: app={} arrived before schema, held", job.appId);
            return;
        }

        g_cbNewHdr = static_cast<uint32>(hdr.ByteSizeLong());
        if (g_cbNewHdr > kMaxHdrSize || !hdr.SerializeToArray(g_NewHdr, kMaxHdrSize)) return;
        g_NeedReplaceHdr = true;
        g_cbNewBody = static_cast<uint32>(resp.ByteSizeLong());
        if (g_cbNewBody > kMaxBodySize || !resp.SerializeToArray(g_NewBody, kMaxBodySize)) return;
        g_NeedReplaceBody = true;
        LOG_ACHIEVEMENT_INFO("GetUserAchievements recv: app={} eresult=OK, {} group(s), {}/{} achievements unlocked",
                             job.appId, resp.groups_size(), nUnlocked, resp.achievements_size());
    }

    // Deliver queued rebuilt replies by borrowing the carrier packet for one
    // oRecvPkt call each (same trick as Cloud::Drain), after first releasing
    // any held reply whose schema never showed.
    void DrainAchievements(void* pThis, CNetPacket* pCarrier,
                           bool (*invokeOriginal)(void*, CNetPacket*))
    {
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard ach(g_AchMutex);
            for (auto h = g_HeldUserAch.begin(); h != g_HeldUserAch.end();) {
                if (AchievementsLogic::ShouldReleaseHeld(now - h->at)) { QueueHeldUserAch(*h); h = g_HeldUserAch.erase(h); }
                else ++h;
            }
        }

        for (;;) {
            std::vector<uint8> pkt;
            {
                // Pop under the lock, deliver outside it (invokeOriginal re-enters Steam).
                std::lock_guard ach(g_AchMutex);
                if (g_UserAchPending.empty()) break;
                pkt = std::move(g_UserAchPending.front());
                g_UserAchPending.pop_front();
            }

            uint8* origData = NetPkt::Data(pCarrier);
            const uint32 origSize = NetPkt::Size(pCarrier);
            NetPkt::Data(pCarrier) = pkt.data();
            NetPkt::Size(pCarrier) = static_cast<uint32>(pkt.size());
            invokeOriginal(pThis, pCarrier);
            NetPkt::Data(pCarrier) = origData;
            NetPkt::Size(pCarrier) = origSize;
            LOG_ACHIEVEMENT_DEBUG("GetUserAchievements: delivered {}-byte held reply", pkt.size());
        }
    }

} // namespace Hooks_NetPacket_UserStats


// ════════════════════════════════════════════════════════════════
//  Hooks_NetPacket_ETicket
//
//  Incoming: CMsgClientRequestEncryptedAppTicketResponse (eMsg 5527)
// ════════════════════════════════════════════════════════════════
namespace Hooks_NetPacket_ETicket {

    void HandleEncryptedAppTicketResponse(const uint8* pBody, uint32 cbBody)
    {
        CMsgClientRequestEncryptedAppTicketResponse resp;
        if (!resp.ParseFromArray(pBody, cbBody)) {
            LOG_NETPACKET_WARN("ClientRequestEncryptedAppTicketResponse: failed to ParseFromArray");
            return;
        }
        LOG_NETPACKET_DEBUG("ClientRequestEncryptedAppTicketResponse: original: appid={} eresult={} bytes={}",
                            resp.app_id(), resp.eresult(), cbBody);

        if (resp.eresult() == k_EResultOK) return;
        if (!LuaConfig::HasDepot(resp.app_id())) return;

        auto ticket = AppTicket::GetEncryptedTicketFromCredentialStore(resp.app_id());
        if (ticket.empty()) return;

        if (!resp.mutable_encrypted_app_ticket()->ParseFromArray(
                ticket.data(), static_cast<int>(ticket.size()))) {
            LOG_NETPACKET_WARN("ClientRequestEncryptedAppTicketResponse: failed to ParseFromArray EncryptedAppTicket");
            return;
        }

        resp.set_eresult(k_EResultOK);

        auto encSize = resp.ByteSizeLong();
        if (encSize > sizeof(g_NewBody)) {
            LOG_NETPACKET_WARN("ClientRequestEncryptedAppTicketResponse: modified message too large");
            return;
        }
        if (!resp.SerializeToArray(g_NewBody, sizeof(g_NewBody))) {
            LOG_NETPACKET_WARN("ClientRequestEncryptedAppTicketResponse: failed to SerializeToArray modified response");
            return;
        }
        
        LOG_NETPACKET_DEBUG("ClientRequestEncryptedAppTicketResponse: modified: appid={} eresult={} bytes={}",
                            resp.app_id(), resp.eresult(), encSize);

        g_cbNewBody = static_cast<uint32>(encSize);
        g_NeedReplaceBody = true;
    }

} // namespace Hooks_NetPacket_ETicket


// ════════════════════════════════════════════════════════════════
//  Hooks_NetPacket_OwnershipTicket
//
//  Incoming: MsgClientGetAppOwnershipTicketResponse (eMsg 858).
//  Some Denuvo titles (e.g. Suicide Squad: KTJL) verify ownership via this
//  network message instead of the IPC GetAppOwnershipTicketExtendedData hook,
//  so OST's IPC ownership spoof never engages and the real (non-owning) account
//  leaks through -> 88500012. 858 is a legacy NON-protobuf message with no
//  schema in-tree and responses of varying size, so log the raw layout first;
//  the spoof (inject the owner's signed ticket from the credential store) is
//  wired once the exact field offsets are confirmed from a live capture.
// ════════════════════════════════════════════════════════════════
namespace Hooks_NetPacket_OwnershipTicket {

    void HandleRecv(const uint8* pBody, uint32 cbBody)
    {
        CMsgClientGetAppOwnershipTicketResponse resp;
        if (!resp.ParseFromArray(pBody, cbBody)) {
            LOG_NETPACKET_WARN("OwnershipTicketResponse[858]: failed to ParseFromArray (cbBody={})", cbBody);
            return;
        }

        // Steam already returned a valid ticket (account owns it) — leave it.
        if (resp.eresult() == k_EResultOK) return;
        if (!LuaConfig::HasDepot(resp.app_id())) return;

        [[maybe_unused]] const int32 origEresult = resp.eresult();

        // Prefer the credential-store ticket when it is already valid: that
        // ensures GetAppOwnershipTicketExtendedData and the 858 response hand
        // Denuvo the identical bytes. Serving a different (backend-minted) ticket
        // here caused a cross-check mismatch → 012 even when the SteamID was the
        // same account. Only mint from the backend when the credential store has
        // no valid ticket (existingSteamId == 0).
        auto stored = AppTicket::GetAppOwnershipTicketFromCredentialStore(resp.app_id());
        const uint64_t existingSteamId = AppTicket::ExtractSteamIdFromTicketBytes(stored);

        std::vector<uint8_t> ticketBytes;
        if (existingSteamId != 0) {
            ticketBytes = std::move(stored);
        } else {
            auto minted = EticketClient::FetchOwnershipTicket(resp.app_id(), {}, 0);
            if (!minted) {
                LOG_NETPACKET_WARN("OwnershipTicketResponse[858]: appid={} eresult={} but no owner ticket available",
                                   resp.app_id(), origEresult);
                return;
            }
            ticketBytes = std::move(*minted);
        }

        resp.set_ticket(ticketBytes.data(), ticketBytes.size());
        resp.set_eresult(k_EResultOK);

        const auto encSize = resp.ByteSizeLong();
        if (encSize > sizeof(g_NewBody)) {
            LOG_NETPACKET_WARN("OwnershipTicketResponse[858]: modified message too large ({})", encSize);
            return;
        }
        if (!resp.SerializeToArray(g_NewBody, sizeof(g_NewBody))) {
            LOG_NETPACKET_WARN("OwnershipTicketResponse[858]: failed to SerializeToArray");
            return;
        }

        g_cbNewBody = static_cast<uint32>(encSize);
        g_NeedReplaceBody = true;
        LOG_NETPACKET_INFO("OwnershipTicketResponse[858]: spoofed appid={} ticket_bytes={} (orig eresult={} -> OK)",
                           resp.app_id(), ticketBytes.size(), origEresult);
    }

} // namespace Hooks_NetPacket_OwnershipTicket


// ════════════════════════════════════════════════════════════════
//  Hooks_NetPacket_Licenses
//
//  Incoming: CMsgClientLicenseList (eMsg 780)
//
//  Steam sends this once shortly after logon. It is the only place the
//  full set of owned package ids appears — CheckAppOwnership answers per
//  app and only for apps something asks about, so it can never enumerate.
//  Read-only: the message is handed on untouched.
// ════════════════════════════════════════════════════════════════
namespace Hooks_NetPacket_Licenses {

    void HandleRecv(const uint8* pBody, uint32 cbBody)
    {
        std::vector<LicenseListLogic::LicenseEntry> parsed;
        if (!LicenseListLogic::ParseOwnedLicenses(pBody, cbBody, parsed)) {
            LOG_PACKAGE_WARN("LicenseList: failed to parse CMsgClientLicenseList");
            return;
        }

        std::vector<Hooks_Package::License> licenses;
        licenses.reserve(parsed.size());
        for (const auto& lic : parsed)
            licenses.push_back({static_cast<PackageId_t>(lic.packageId), lic.accessToken});

        LOG_PACKAGE_INFO("LicenseList: {} license(s)", licenses.size());

        Hooks_Package::OnLicenseList(std::move(licenses));
        Hooks_Package::TryDumpOwnedDepots();
    }

} // namespace Hooks_NetPacket_Licenses


// ════════════════════════════════════════════════════════════════
//  Hooks_NetPacket_ManifestProbe
//
//  Originates ContentServerDirectory.GetManifestRequestCode#1 rather
//  than waiting for Steam to ask, and logs the code that comes back.
//
//  Everything else in this file reacts: it rewrites frames Steam is
//  already sending, or manufactures inbound ones. This is the only
//  path that initiates, which needs three things Steam normally
//  supplies and we have to borrow:
//
//    * the websocket object    -- only visible inside the send hook
//    * a valid header          -- steamid/session must be right, so a
//                                real outbound header is kept as a
//                                template rather than built from parts
//    * a jobid                 -- taken from a high, distinctive range
//                                so it can never collide with Steam's
//
//  Calling oBBuildAndAsyncSendFrame directly bypasses the send hook,
//  so Hooks_NetPacket_Manifest::HandleSend never sees these and no
//  provider fetch is started for them. The reply still passes through
//  that namespace's HandleRecv, which bails on an unrecognised jobid.
//
//  Inert until something calls Request() -- nothing in this fork does
//  yet (upstream's file-watcher trigger, manifest_probe.txt, is
//  deliberately not ported here; see the Fase C session audit). Wired
//  up next by ManifestDonor's own mint cycle.
// ════════════════════════════════════════════════════════════════
namespace Hooks_NetPacket_ManifestProbe {

    // Captured from the send hook; needed to transmit at all. The send
    // trampoline is handed over rather than referenced directly, because
    // HOOK_FUNC declares it further down this file.
    using SendFrameFn = bool(__fastcall*)(void*, EWebSocketOpCode, uint8*, uint32);
    void*       g_pWebSocket = nullptr;
    SendFrameFn g_sendFrame  = nullptr;

    // A real outbound ServiceMethodCallFromClient header, kept whole and
    // reused. Cheaper and far more robust than assembling one: whatever
    // routing fields Steam includes come along automatically.
    std::vector<uint8> g_HdrTemplate;
    std::mutex         g_Mutex;

    // Range check (kJobIdBase / IsSyntheticJobId) lives in ManifestProbeLogic
    // so it is unit-testable without the hook engine or protobuf messages.
    uint64 g_NextJobId = ManifestProbeLogic::kJobIdBase;

    struct Pending {
        AppId_t appId;
        uint32  depotId;
        uint64  manifestGid;
        std::promise<uint64> result;
        std::chrono::steady_clock::time_point sentAt;
    };
    std::unordered_map<uint64, Pending> g_Pending;

    // Steam answers everything it is asked, but a disconnect between send and
    // reply would otherwise leave a promise nobody ever fulfils and a caller
    // blocked on it forever. Swept on each new request.
    constexpr auto kPendingTimeout = std::chrono::seconds(30);

    void ExpireStale()   // caller holds g_Mutex
    {
        const auto now = std::chrono::steady_clock::now();
        for (auto it = g_Pending.begin(); it != g_Pending.end(); ) {
            if (now - it->second.sentAt > kPendingTimeout) {
                LOG_MANIFEST_WARN("ManifestProbe: no reply for depot {} (jobid={}) after {}s",
                                  it->second.depotId, it->first,
                                  std::chrono::duration_cast<std::chrono::seconds>(kPendingTimeout).count());
                it->second.result.set_value(0);
                it = g_Pending.erase(it);
            } else {
                ++it;
            }
        }
    }

    void CaptureContext(void* pObject, SendFrameFn sendFrame,
                        const uint8* pHdr, uint32 cbHdr)
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (pObject)   g_pWebSocket = pObject;
        if (sendFrame) g_sendFrame  = sendFrame;
        if (g_HdrTemplate.empty() && pHdr && cbHdr)
            g_HdrTemplate.assign(pHdr, pHdr + cbHdr);
    }

    bool Ready()
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        return g_pWebSocket && g_sendFrame && !g_HdrTemplate.empty();
    }

    // Sends the request and hands back a future for the code. A future holding
    // 0 means the request failed, was refused by Steam, or timed out -- callers
    // treat all three the same way.
    std::future<uint64> Request(AppId_t appId, uint32 depotId, uint64 manifestGid)
    {
        // Every early exit resolves the promise with 0 rather than dropping it,
        // so a caller waiting on the future is never left hanging on a request
        // that was never sent.
        std::promise<uint64> promise;
        std::future<uint64>  future = promise.get_future();
        auto failWith = [&promise, &future]() -> std::future<uint64> {
            promise.set_value(0);
            return std::move(future);
        };

        std::vector<uint8> hdrTemplate;
        void*       ws    = nullptr;
        SendFrameFn send  = nullptr;
        uint64      jobId = 0;
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            ExpireStale();
            if (!g_pWebSocket || !g_sendFrame || g_HdrTemplate.empty()) {
                LOG_MANIFEST_WARN("ManifestProbe: no send context captured yet "
                                  "(websocket={}, sendFn={}, header={} bytes) - is Steam logged in?",
                                  g_pWebSocket != nullptr, g_sendFrame != nullptr,
                                  g_HdrTemplate.size());
                return failWith();
            }
            hdrTemplate = g_HdrTemplate;
            ws          = g_pWebSocket;
            send        = g_sendFrame;
            jobId       = ++g_NextJobId;
        }

        CMsgProtoBufHeader hdr;
        if (!hdr.ParseFromArray(hdrTemplate.data(), static_cast<int>(hdrTemplate.size()))) {
            LOG_MANIFEST_WARN("ManifestProbe: header template failed to parse");
            return failWith();
        }
        hdr.set_target_job_name("ContentServerDirectory.GetManifestRequestCode#1");
        hdr.set_jobid_source(jobId);
        hdr.clear_jobid_target();

        CContentServerDirectory_GetManifestRequestCode_Request req;
        req.set_app_id(appId);
        req.set_depot_id(depotId);
        req.set_manifest_id(manifestGid);

        const uint32 cbHdr  = static_cast<uint32>(hdr.ByteSizeLong());
        const uint32 cbBody = static_cast<uint32>(req.ByteSizeLong());
        std::vector<uint8> frame(sizeof(MsgHdr) + cbHdr + cbBody);

        auto* mhdr = reinterpret_cast<MsgHdr*>(frame.data());
        mhdr->eMsg = static_cast<EMsg>(
            static_cast<uint32>(k_EMsgServiceMethodCallFromClient) | kMsgHdrProtoFlag);
        mhdr->headerLength = cbHdr;

        if (!hdr.SerializeToArray(frame.data() + sizeof(MsgHdr), cbHdr) ||
            !req.SerializeToArray(frame.data() + sizeof(MsgHdr) + cbHdr, cbBody)) {
            LOG_MANIFEST_WARN("ManifestProbe: failed to serialise request frame");
            return failWith();
        }

        // Registered before sending: the reply can arrive on another thread the
        // instant the frame goes out, and it must find the entry already there.
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            Pending& p     = g_Pending[jobId];
            p.appId        = appId;
            p.depotId      = depotId;
            p.manifestGid  = manifestGid;
            p.result       = std::move(promise);
            p.sentAt       = std::chrono::steady_clock::now();
        }

        LOG_MANIFEST_INFO("ManifestProbe send: app={} depot={} gid={} jobid={} ({} bytes)",
                          appId, depotId, manifestGid, jobId, frame.size());

        if (!send(ws, k_eWebSocketOpCode_Binary,
                  frame.data(), static_cast<uint32>(frame.size()))) {
            LOG_MANIFEST_WARN("ManifestProbe: send returned false for jobid={}", jobId);
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Pending.find(jobId);
            if (it != g_Pending.end()) {
                it->second.result.set_value(0);
                g_Pending.erase(it);
            }
        }
        return future;
    }

    // True when the reply belonged to us, meaning the normal manifest
    // handler should not look at it.
    bool HandleRecv(const uint8* pBody, uint32 cbBody, const uint8* pHdr, uint32 cbHdr)
    {
        CMsgProtoBufHeader hdr;
        if (!hdr.ParseFromArray(pHdr, cbHdr) || !hdr.has_jobid_target()) return false;

        const uint64 jobId = hdr.jobid_target();
        if (!ManifestProbeLogic::IsSyntheticJobId(jobId)) return false;   // cheap reject before locking

        AppId_t appId = 0;
        uint32  depotId = 0;
        uint64  gid = 0;
        std::promise<uint64> result;
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Pending.find(jobId);
            if (it == g_Pending.end()) return false;
            appId   = it->second.appId;
            depotId = it->second.depotId;
            gid     = it->second.manifestGid;
            result  = std::move(it->second.result);
            g_Pending.erase(it);
        }

        CContentServerDirectory_GetManifestRequestCode_Response resp;
        if (!resp.ParseFromArray(pBody, cbBody)) {
            LOG_MANIFEST_WARN("ManifestProbe recv: failed to parse response for jobid={}", jobId);
            result.set_value(0);
            return true;
        }

        const uint64 code = resp.has_manifest_request_code() ? resp.manifest_request_code() : 0;
        // Only consumed by the LOG_MANIFEST_* calls below, which are no-ops in
        // Release (see the OPENSTEAMTOOL_LOGGING_ENABLED comment in
        // CMakeLists.txt) -- maybe_unused avoids an unused-variable warning
        // in that config, same idiom as ManifestClient.cpp's providerName.
        [[maybe_unused]] const int32 res = hdr.has_eresult() ? hdr.eresult() : 0;

        if (code) {
            LOG_MANIFEST_INFO("ManifestProbe recv: app={} depot={} gid={} -> code received (eresult={})",
                              appId, depotId, gid, res);
        } else {
            // eresult 2 is generic failure, which normally means the depot is
            // not licensed to this account. eresult 8 (InvalidParam) has also
            // been seen on an app_id=0 request for a depot the account does
            // own -- 0 satisfies the access check most of the time but not
            // reliably, so a failure here is not proof of missing ownership.
            LOG_MANIFEST_WARN("ManifestProbe recv: app={} depot={} gid={} -> NO CODE (eresult={})",
                              appId, depotId, gid, res);
        }
        result.set_value(code);
        return true;
    }

} // namespace Hooks_NetPacket_ManifestProbe


// ════════════════════════════════════════════════════════════════
//  Hooks_NetPacket_Manifest
//
//  Outgoing: ContentServerDirectory.GetManifestRequestCode#1  (eMsg 151)
//  Incoming: ContentServerDirectory.GetManifestRequestCode#1  (eMsg 147)
//
//  Launches an async HTTP fetch on send; the recv handler waits up to
//  12 s for the result and patches both header (eresult=OK) and body
//  (manifest_request_code).  On timeout or failure the original
//  response passes through unmodified.
// ════════════════════════════════════════════════════════════════
namespace Hooks_NetPacket_Manifest {

    std::unordered_map<uint64, std::shared_future<uint64>> g_CodeFutures;
    std::mutex g_CodeMutex;
    constexpr uint32 kMaxWaitSeconds = 12;

    // Passive capture: jobid_source -> (depot, gid) for every outgoing request,
    // so HandleRecv can harvest the genuine code Steam returns for depots this
    // account can access. Capped to bound memory if a reply never arrives.
    struct SentReq { uint32 depot; uint64 gid; };
    std::unordered_map<uint64, SentReq> g_SentRequests;
    std::mutex g_SentMutex;
    constexpr size_t kMaxSentTracked = 4096;

    bool HandleSend(const uint8* pBody, uint32 cbBody,
                    const uint8* pHdr, uint32 cbHdr)
    {
        CContentServerDirectory_GetManifestRequestCode_Request req;
        if (!req.ParseFromArray(pBody, cbBody)) {
            LOG_MANIFEST_WARN("GetManifestRequestCode: failed to parse request");
            return false;
        }
        if (!req.has_depot_id() || !req.has_manifest_id()) return false;

        const uint64 manifestGid = req.manifest_id();
        const uint32 depotId     = req.depot_id();
        const uint32 appId       = req.has_app_id() ? req.app_id() : 0;

        // Parse the header up front: jobid_source correlates the reply, and
        // both the passive-capture and injection paths below need it.
        CMsgProtoBufHeader hdr;
        const bool haveJob = hdr.ParseFromArray(pHdr, cbHdr) && hdr.has_jobid_source();
        const uint64 jobId = haveJob ? hdr.jobid_source() : 0;

        // Passive capture: remember this request so HandleRecv can harvest the
        // real code Steam is about to return -- every request, not just Lua
        // ones, because a genuine code from any depot the user actually
        // downloads is worth donating and costs no extra Steam traffic. Gated
        // on [donate] (default off, see ManifestDonor.h) at BOTH ends: here
        // (nothing is even tracked when disabled) and again in
        // SubmitCapturedCode below (so toggling it off mid-flight still stops
        // the submit even for an already-tracked request).
        if (ManifestDonorLogic::ShouldTrackSentRequest(haveJob, Config::GetDonateSettings().enabled)) {
            const std::lock_guard<std::mutex> lock(g_SentMutex);
            if (g_SentRequests.size() < kMaxSentTracked)
                g_SentRequests[jobId] = {depotId, manifestGid};
        }

        // ── Injection path: only Lua depots get their code fetched and
        //    swapped for a fetched one. Everything else passes through
        //    untouched (and was a passive-capture candidate above). ────────
        if (!LuaConfig::HasDepot(depotId)) return false;

        if (!haveJob) {
            LOG_MANIFEST_WARN("GetManifestRequestCode: missing jobid_source in header");
            return false;
        }

        LOG_MANIFEST_DEBUG("GetManifestRequestCode send: depot={} gid={} jobid={} app_id={}",
                            depotId, manifestGid, jobId, appId);

        // Opt-in ([cache] url) pre-seed of <steam>\depotcache for the EXACT
        // manifest Steam is asking a code for. This request is the ground
        // truth of what Steam will download. Detached + best-effort; if the
        // archive has it, Steam's own retry (~30 s) finds the manifest on
        // disk and skips the code path entirely. A miss just falls through
        // to the fetched-code attempt below, unchanged. Gated at this call
        // site (not just inside ManifestCache) so nothing is spawned at all
        // when the feature is off.
        if (!Config::GetCacheSettings().url.empty()) {
            OSTPlatform::Thread::StartDetached([appId, depotId, manifestGid]() -> uint32_t {
                ManifestCache::EnsureCached(appId, depotId, manifestGid);
                return 0;
            });
        }

        // A promise, not std::async: the last future of an std::async task blocks in its
        // destructor until the fetch ends, which would make the recv-side timeout useless.
        auto promise = std::make_shared<std::promise<uint64>>();
        std::shared_future<uint64> result = promise->get_future().share();
        const bool started = OSTPlatform::Thread::StartDetached(
            [promise, manifestGid, depotId, appId]() -> uint32_t {
                uint64 code = 0;
                try {
                    ManifestClient::FetchManifestRequestCode(manifestGid, &code, appId, depotId);
                } catch (...) {
                    LOG_MANIFEST_WARN("GetManifestRequestCode: fetch threw, gid={}", manifestGid);
                    code = 0;
                }
                promise->set_value(code);   // always: future.get() must not see a broken promise
                return 0;
            });
        if (!started) return false;

        {
            std::lock_guard<std::mutex> lock(g_CodeMutex);
            g_CodeFutures[jobId] = std::move(result);
        }

        return false; // Don't modify the outgoing request body
    }

    void HandleRecv(const uint8* pBody, uint32 cbBody,
                    const uint8* pHdr, uint32 cbHdr)
    {
        CMsgProtoBufHeader hdr;
        if (!hdr.ParseFromArray(pHdr, cbHdr)){
            LOG_MANIFEST_WARN("GetManifestRequestCode recv: failed to ParseFromArray original header");
            return;
        }

        uint64 jobId = hdr.jobid_target();

        // Passive capture: harvest the genuine code from this reply before the
        // injection path below can overwrite the body. Only real successes for a
        // request we tracked on send; the injected (non-owned) case naturally
        // filters out here because Steam's own reply carries no valid code.
        {
            SentReq sent{0, 0};
            bool tracked = false;
            {
                const std::lock_guard<std::mutex> lock(g_SentMutex);
                auto it = g_SentRequests.find(jobId);
                if (it != g_SentRequests.end()) {
                    sent = it->second;
                    tracked = true;
                    g_SentRequests.erase(it);
                }
            }
            if (tracked && hdr.eresult() == static_cast<int32_t>(k_EResultOK)) {
                CContentServerDirectory_GetManifestRequestCode_Response resp;
                if (resp.ParseFromArray(pBody, cbBody) &&
                    resp.has_manifest_request_code() && resp.manifest_request_code()) {
                    const uint64 code = resp.manifest_request_code();
                    LOG_MANIFEST_DEBUG("GetManifestRequestCode recv: captured genuine code "
                                       "for depot={} gid={}", sent.depot, sent.gid);
                    ManifestDonor::SubmitCapturedCode(sent.depot, sent.gid, code);
                }
            }
        }

        std::shared_future<uint64> future;

        {
            std::lock_guard<std::mutex> lock(g_CodeMutex);
            auto it = g_CodeFutures.find(jobId);
            if (it == g_CodeFutures.end()) return;
            future = it->second;
            g_CodeFutures.erase(it); // Always clean up immediately
        }
        // Wait up to kMaxWaitSeconds seconds for the HTTP fetch to complete
        auto status = future.wait_for(std::chrono::seconds(kMaxWaitSeconds));
        if (status != std::future_status::ready) {
            LOG_MANIFEST_WARN("GetManifestRequestCode recv: HTTP timed out for jobid={}", jobId);
            return;
        }

        uint64 code = future.get();
        if (!code) {
            LOG_MANIFEST_WARN("GetManifestRequestCode recv: HTTP returned 0 for jobid={}", jobId);
            return;
        }

        LOG_MANIFEST_DEBUG("GetManifestRequestCode recv: injecting code for jobid={}", jobId);

        // Header: set eresult=OK
        hdr.set_eresult(static_cast<int32_t>(k_EResultOK));
        g_cbNewHdr = static_cast<uint32>(hdr.ByteSizeLong());
        if (g_cbNewHdr > kMaxHdrSize || !hdr.SerializeToArray(g_NewHdr, kMaxHdrSize)){
            LOG_MANIFEST_WARN("GetManifestRequestCode recv: failed to SerializeToArray modified header,"
                    "g_cbNewHdr: {}, kMaxHdrSize: {}", g_cbNewHdr, kMaxHdrSize);
            return;
        }
        g_NeedReplaceHdr = true;

        // Body: set manifest_request_code
        CContentServerDirectory_GetManifestRequestCode_Response resp;
        resp.set_manifest_request_code(code);

        g_cbNewBody = static_cast<uint32>(resp.ByteSizeLong());
        if (g_cbNewBody > kMaxBodySize || !resp.SerializeToArray(g_NewBody, kMaxBodySize)){
            LOG_MANIFEST_WARN("GetManifestRequestCode recv: failed to SerializeToArray modified body,"
                "g_cbNewBody:{}, kMaxBodySize:{}", g_cbNewBody, kMaxBodySize);
            return;
        }
        g_NeedReplaceBody = true;
    }

} // namespace Hooks_NetPacket_Manifest


// ════════════════════════════════════════════════════════════════
//  Hooks_NetPacket_RichPresence
//
//  Outgoing: CMsgClientGamesPlayed   (eMsg 742 / 5410)
//  Incoming: CMsgClientPersonaState  (eMsg 766)
//
//  The server drops friend-side broadcasts for unowned AppIds, so the
//  banner stays on the last cached state.  Cache real self-pushes and
//  re-deliver a patched copy through oRecvPkt by borrowing the next
//  carrier packet's data pointer.
// ════════════════════════════════════════════════════════════════
namespace Hooks_NetPacket_RichPresence {

    // Thread model: TrackSend / TrackRPSend run in the send hook, HandleRecv /
    // TryInject in the RecvPkt hook. They share everything below (playing appid,
    // self SteamID, the cached self-PersonaState template, the manufactured
    // inject packet and the per-app RP KVs), so g_RPMutex guards ALL of it.
    // ApplyGameFields / BuildInject expect the caller to hold it. It is never held
    // across CloudRedirectHost calls or oRecvPkt (invokeOriginal).
    //
    // LOCK HIERARCHY (v1.3.4) -- the single place this is written down:
    //   g_RPMutex  ->  Hooks_Misc g_GameNameCacheMutex   (the ONLY nesting)
    //     ApplyGameFields calls Hooks_Misc::TryGetCachedGameName under g_RPMutex;
    //     g_GameNameCacheMutex is a leaf and never takes another lock nor calls
    //     into Steam while held.
    //   Independent leaves, never held together with any other of our locks:
    //     Hooks_NetPacket_UserStats::g_JobMutex, Hooks_NetPacket_UserStats::g_AchMutex
    //     (job lookups finish before g_AchMutex is taken), and AppTicket.cpp's
    //     PickForgeSourceTicket cacheMutex (GetActiveUser runs before it, the
    //     Hooks_Decryption fallback probes after it).
    //   None of them is held across invokeOriginal, CloudRedirectHost::* or a
    //   Steam AppInfo lookup. Adding a new nesting means updating this comment.
    std::mutex g_RPMutex;

    AppId_t g_PlayingAppId = 0;
    uint64  g_LocalSteamId = 0;

    // Most recent self-PersonaState bytes captured from a real server push.
    // Reused as the template every game launch.
    uint8   g_SelfHdr [kMaxHdrSize];
    uint32  g_cbSelfHdr      = 0;
    uint8   g_SelfBody[kMaxBodySize];
    uint32  g_cbSelfBody     = 0;
    bool    g_HaveSelfCached = false;

    // Manufactured PersonaState packet (eMsg 766) ready to inject.
    uint8   g_InjectPkt[kMaxPacketSize];
    uint32  g_cbInjectPkt   = 0;
    bool    g_InjectPending = false;

    // Rich presence KVs per AppId, captured from outbound
    // CMsgClientRichPresenceUpload.  Per-AppId so a multi-game stack
    // does not conflate KV state.
    std::unordered_map<AppId_t, std::vector<std::pair<std::string, std::string>>> g_RPKvsByAppId;

    // The binary-KV1 parser (RichPresenceLogic::ExtractStringKVs) and the
    // track / flag / capture decisions below live in Hook/RichPresenceLogic.h.

    // Patch the self Friend entry with the appid (0 = stopped) and per-app
    // KVs.  Mask status_flags's RichPresence bit (0x1000) on appid + empty
    // KVs so a freshly launched game's first inject does not wipe the UI's
    // m_mapRichPresence, which is rebuilt from rich_presence() whenever
    // that bit is set.
    static void ApplyGameFields(CMsgClientPersonaState& msg,
                                CMsgClientPersonaState::Friend* entry,
                                AppId_t appid)
    {
        if (appid) {
            entry->set_game_played_app_id(appid);
            entry->set_gameid(static_cast<uint64>(appid));
            // Cache-only: we hold g_RPMutex here, and a cache miss would call into
            // Steam's AppInfo cache (unknown internal locks -> lock-order risk).
            // TrackSend warms this entry before it ever sets g_PlayingAppId.
            if (auto name = Hooks_Misc::TryGetCachedGameName(appid); name && !name->empty())
                entry->set_game_name(*name);
            entry->clear_rich_presence();
            auto it = g_RPKvsByAppId.find(appid);
            const bool hasKvs = (it != g_RPKvsByAppId.end()) && !it->second.empty();
            if (hasKvs) {
                for (const auto& [k, v] : it->second) {
                    auto* kv = entry->add_rich_presence();
                    kv->set_key(k);
                    kv->set_value(v);
                }
            }
            msg.set_status_flags(
                RichPresenceLogic::WithRichPresenceFlag(msg.status_flags(), appid, hasKvs));
        } else {
            entry->clear_game_played_app_id();
            entry->clear_gameid();
            entry->clear_game_name();
            entry->clear_rich_presence();
            msg.set_status_flags(
                RichPresenceLogic::WithRichPresenceFlag(msg.status_flags(), appid, /*hasKvs=*/false));
        }
    }

    static bool BuildInject(AppId_t appid)
    {
        if (!g_HaveSelfCached) return false;

        CMsgClientPersonaState msg;
        if (!msg.ParseFromArray(g_SelfBody, g_cbSelfBody)) return false;

        // Find our entry (a self-push always contains it).
        CMsgClientPersonaState::Friend* entry = nullptr;
        for (int i = 0; i < msg.friends_size(); ++i) {
            auto* f = msg.mutable_friends(i);
            if (f->has_friendid() && f->friendid() == g_LocalSteamId) {
                entry = f;
                break;
            }
        }
        if (!entry) return false;

        ApplyGameFields(msg, entry, appid);

        uint32 hdrSize  = g_cbSelfHdr;
        uint32 bodySize = static_cast<uint32>(msg.ByteSizeLong());
        uint32 total    = sizeof(MsgHdr) + hdrSize + bodySize;
        if (total > sizeof(g_InjectPkt) || bodySize > kMaxBodySize) {
            LOG_RICHPRESENCE_WARN("Inject packet too large ({} bytes)", total);
            return false;
        }

        auto* mhdr = reinterpret_cast<MsgHdr*>(g_InjectPkt);
        mhdr->eMsg = static_cast<EMsg>(
            static_cast<uint32>(k_EMsgClientPersonaState) | kMsgHdrProtoFlag);
        mhdr->headerLength = hdrSize;
        memcpy(g_InjectPkt + sizeof(MsgHdr), g_SelfHdr, hdrSize);
        if (!msg.SerializeToArray(g_InjectPkt + sizeof(MsgHdr) + hdrSize, bodySize))
            return false;

        g_cbInjectPkt = total;
        LOG_RICHPRESENCE_INFO("Built inject for appid {} ({} bytes)", appid, total);
        return true;
    }

    // Decode outbound CMsgClientRichPresenceUpload into per-AppId KVs
    // and stage a fresh PersonaState inject.
    AppId_t GetPlayingAppId()
    {
        std::lock_guard lk(g_RPMutex);
        return g_PlayingAppId;
    }

    void TrackRPSend(const uint8* pBody, uint32 cbBody)
    {
        std::lock_guard lk(g_RPMutex);
        if (!RichPresenceLogic::ShouldCaptureRpUpload(g_LocalSteamId, g_PlayingAppId)) return;

        CMsgClientRichPresenceUpload up;
        if (!up.ParseFromArray(pBody, cbBody)) return;
        if (!up.has_rich_presence_kv()) return;

        const std::string& kv = up.rich_presence_kv();
        auto& kvs = g_RPKvsByAppId[g_PlayingAppId];
        kvs.clear();
        RichPresenceLogic::ExtractStringKVs(reinterpret_cast<const uint8*>(kv.data()),
                                            static_cast<uint32>(kv.size()), kvs);
        LOG_RICHPRESENCE_DEBUG("RP upload appid={}: kv_bytes={} extracted={} pairs",
            g_PlayingAppId, kv.size(), kvs.size());

        if (BuildInject(g_PlayingAppId)) g_InjectPending = true;
    }

    void TrackSend(const CMsgClientGamesPlayed& msg, const uint8* pHdr, uint32 cbHdr)
    {
        // Steam stacks running games in games_played; the banner follows
        // the tail (most recently launched).  Mirror that — only the
        // tail's appid drives our inject.
        AppId_t topmost = 0;
        if (msg.games_played_size() > 0) {
            topmost = RichPresenceLogic::AppIdFromGameId(
                msg.games_played(msg.games_played_size() - 1).game_id());
        }

        // Only track when the topmost is an unlocked AppId we can inject for.
        // Owned games on top let the server's natural broadcast paint the
        // cache; -onlinefix games are already handled by the OnlineFix path.
        AppId_t newTracked = 0;
        if (RichPresenceLogic::ShouldTrackAppId(topmost, LuaConfig::HasDepot(topmost),
                                                /*isOnlineFix=*/topmost == kOnlineFixAppId))
            newTracked = topmost;

        // Resolve (and cache) the game name BEFORE taking g_RPMutex: ApplyGameFields
        // only reads the cache, so Steam's AppInfo lookup never runs under our lock.
        if (newTracked != 0)
            (void)Hooks_Misc::GetGameNameByAppID(newTracked);

        uint32_t capturedAccountId = 0;   // CloudRedirectHost is called after unlocking
        AppId_t oldTracked = 0;
        {
            std::lock_guard lk(g_RPMutex);

            if (g_LocalSteamId == 0) {
                CMsgProtoBufHeader hdr;
                if (hdr.ParseFromArray(pHdr, cbHdr) && hdr.has_steamid() && hdr.steamid()) {
                    g_LocalSteamId = hdr.steamid();
                    LOG_RICHPRESENCE_DEBUG("Captured local SteamID 0x{:X}", g_LocalSteamId);
                    capturedAccountId = static_cast<uint32_t>(g_LocalSteamId & 0xFFFFFFFF);
                }
            }

            // oldTracked is what we tracked before this message (also the "same
            // appid" case, which falls through to the SetAccountId call below).
            const RichPresenceLogic::TrackAction action =
                RichPresenceLogic::DecideTrackAction(g_PlayingAppId, newTracked, topmost);
            oldTracked = g_PlayingAppId;
            if (action != RichPresenceLogic::TrackAction::Unchanged) {
                g_PlayingAppId = newTracked;

                if (action == RichPresenceLogic::TrackAction::InjectGame) {
                    LOG_RICHPRESENCE_INFO("Tracking topmost appid {}", newTracked);
                    if (BuildInject(newTracked)) g_InjectPending = true;
                } else if (action == RichPresenceLogic::TrackAction::InjectClear) {
                    // Stack went empty — inject a clear so the cache reverts.
                    LOG_RICHPRESENCE_DEBUG("GamesPlayed empty, scheduling cache clear");
                    if (BuildInject(0)) g_InjectPending = true;
                } else {
                    // DeferToServer: topmost is owned (or -onlinefix); let the
                    // server's broadcast paint it.  Skipping the clear-inject here
                    // avoids a brief "Online" flicker between our drop and the
                    // server's push.
                    LOG_RICHPRESENCE_DEBUG("Topmost is appid {} (owned or onlinefix); deferring to server", topmost);
                }
            }
        }

        if (capturedAccountId != 0)
            CloudRedirectHost::SetAccountId(capturedAccountId);
        if (oldTracked != newTracked) {
            if (oldTracked != 0)
                CloudRedirectHost::NotifyAppRunning(oldTracked, false);
            if (newTracked != 0)
                CloudRedirectHost::NotifyAppRunning(newTracked, true);
        }
    }

    // Cache real self-pushes as the inject template; if we are tracking
    // an unowned game, patch the live message in place so a periodic
    // refresh does not overwrite the injected game info.
    bool HandleRecv(const uint8* pBody, uint32 cbBody, const uint8* pHdr, uint32 cbHdr)
    {
        CMsgClientPersonaState msg;
        if (!msg.ParseFromArray(pBody, cbBody)) return false;

        std::lock_guard lk(g_RPMutex);

        CMsgClientPersonaState::Friend* selfEntry = nullptr;
        for (int i = 0; i < msg.friends_size(); ++i) {
            auto* f = msg.mutable_friends(i);
            if (f->has_friendid() && f->friendid() == g_LocalSteamId) {
                selfEntry = f;
                break;
            }
        }
        if (!selfEntry) return false;

        LOG_RICHPRESENCE_DEBUG(
            "Recv self PersonaState: status_flags=0x{:X} friends_size={}",
            msg.status_flags(), msg.friends_size());

        if (cbHdr <= sizeof(g_SelfHdr) && cbBody <= sizeof(g_SelfBody)) {
            memcpy(g_SelfHdr,  pHdr,  cbHdr);
            memcpy(g_SelfBody, pBody, cbBody);
            g_cbSelfHdr      = cbHdr;
            g_cbSelfBody     = cbBody;
            g_HaveSelfCached = true;
        }

        if (!RichPresenceLogic::ShouldInjectRichPresence(g_PlayingAppId)) return false;

        ApplyGameFields(msg, selfEntry, g_PlayingAppId);
        g_cbNewBody = static_cast<uint32>(msg.ByteSizeLong());
        if (g_cbNewBody > kMaxBodySize) {
            LOG_RICHPRESENCE_WARN("In-place patch too large ({} bytes)", g_cbNewBody);
            return false;
        }
        if (!msg.SerializeToArray(g_NewBody, kMaxBodySize)) {
            LOG_RICHPRESENCE_WARN("In-place patch SerializeToArray failed");
            return false;
        }
        LOG_RICHPRESENCE_INFO("Patched live self push with appid {}", g_PlayingAppId);
        return true;
    }

    // Deliver the pending manufactured PersonaState by borrowing the
    // carrier's data pointer for one oRecvPkt call, then restore.
    void TryInject(void* pThis, CNetPacket* pCarrier,
                   bool (*invokeOriginal)(void*, CNetPacket*))
    {
        // Copy the packet out under the lock: the send hook may rebuild
        // g_InjectPkt at any time, and invokeOriginal must run unlocked.
        std::vector<uint8> pkt;
        {
            std::lock_guard lk(g_RPMutex);
            if (!g_InjectPending || g_cbInjectPkt == 0) return;
            g_InjectPending = false;
            pkt.assign(g_InjectPkt, g_InjectPkt + g_cbInjectPkt);
        }

        uint8* origData = NetPkt::Data(pCarrier);
        const uint32 origSize = NetPkt::Size(pCarrier);
        NetPkt::Data(pCarrier) = pkt.data();
        NetPkt::Size(pCarrier) = static_cast<uint32>(pkt.size());
        invokeOriginal(pThis, pCarrier);
        NetPkt::Data(pCarrier) = origData;
        NetPkt::Size(pCarrier) = origSize;
        LOG_RICHPRESENCE_INFO("Delivered manufactured self-PersonaState ({} bytes)", pkt.size());
    }

} // namespace Hooks_NetPacket_RichPresence


// ════════════════════════════════════════════════════════════════
//  Hooks_NetPacket_OnlineFix
//
//  Outgoing: CMsgClientGamesPlayed (eMsg 742 / 5410)
//
//  When a game launched with -onlinefix reports appid 480, replace
//  game_extra_info with the real game's localized name so friends
//  see the correct title.
// ════════════════════════════════════════════════════════════════
namespace Hooks_NetPacket_OnlineFix {

    bool HandleSend(const uint8* pBody, uint32 cbBody,
                    const uint8* pHdr, uint32 cbHdr)
    {
        CMsgClientGamesPlayed msg;
        if (!msg.ParseFromArray(pBody, cbBody)) {
            LOG_ONLINEFIX_WARN("OnlineFix: failed to parse CMsgClientGamesPlayed");
            return false;
        }
        LOG_ONLINEFIX_DEBUG("OnlineFix: original body: games_played={} bytes={}",
                            msg.games_played_size(), cbBody);

        Hooks_NetPacket_RichPresence::TrackSend(msg, pHdr, cbHdr);

        bool patched = false;
        for (int i = 0; i < msg.games_played_size(); ++i) {
            auto* game = msg.mutable_games_played(i);
            AppId_t appid = static_cast<AppId_t>(game->game_id() & UINT32_MAX);

            // SpawnProcess rewrites pGameID to 480, so game_id is already 480.
            // Fill game_extra_info with the real game name.
            if (appid == kOnlineFixAppId) {
                AppId_t realAppId = Hooks_Misc::ResolveAppId();
                if (realAppId && realAppId != kOnlineFixAppId) {
                    std::string name = Hooks_Misc::GetGameNameByAppID(realAppId);
                    if (!name.empty()) {
                        game->set_game_extra_info(name);
                        patched = true;
                        LOG_ONLINEFIX_INFO("OnlineFix: 480 -> name '{}' (real appid {})",
                            name, realAppId);
                    }
                }
            }
        }

        if (!patched) return false;

        g_cbSendNewBody = static_cast<uint32>(msg.ByteSizeLong());
        if (g_cbSendNewBody > kMaxBodySize) {
            LOG_ONLINEFIX_WARN("OnlineFix: encoded size {} exceeds buffer", g_cbSendNewBody);
            return false;
        }
        if (!msg.SerializeToArray(g_SendNewBody, kMaxBodySize)) {
            LOG_ONLINEFIX_WARN("OnlineFix: failed to SerializeToArray");
            return false;
        }

        LOG_ONLINEFIX_DEBUG("OnlineFix: modified body: games_played={} bytes={}",
                            msg.games_played_size(), g_cbSendNewBody);
        return true;
    }

} // namespace Hooks_NetPacket_OnlineFix


// ════════════════════════════════════════════════════════════════
//  Hooks_NetPacket_Cloud
//
//  Steam Cloud save redirection via CloudRedirect (cloud_redirect.dll).
//
//  Outgoing: ServiceMethodCallFromClient (eMsg 151) with target_job_name
//            "Cloud.*" for an addappid()-unlocked game.
//  Incoming: a synthesized ServiceMethodResponse (eMsg 147) carrying the
//            answer produced by CloudRedirect, correlated by jobid.
//
//  CloudRedirect answers the RPC locally (reading/writing the real save
//  bytes to the user's cloud provider). We therefore SUPPRESS the outbound
//  request (it must not reach Valve) and DELIVER the response the same way
//  the RichPresence path injects packets: by borrowing the next inbound
//  "carrier" packet for one oRecvPkt call (CloudRedirect's "Approach D").
// ════════════════════════════════════════════════════════════════
namespace Hooks_NetPacket_Cloud {

    std::mutex                     g_queueMutex;
    std::deque<std::vector<uint8>> g_pending;        // ready-to-inject 147 packets
    uint64                         g_localSteamId = 0;

    // ── minimal top-level protobuf varint field reader ──────────
    // Avoids pulling the Cloud.* request message definitions into the
    // proto set just to read one appid field.
    static bool ReadVarint(const uint8* d, uint32 size, uint32& pos, uint64& out) {
        out = 0;
        int shift = 0;
        while (pos < size) {
            uint8 b = d[pos++];
            out |= static_cast<uint64>(b & 0x7F) << shift;
            if (!(b & 0x80)) return true;
            shift += 7;
            if (shift >= 64) return false;
        }
        return false;
    }

    static bool FindVarintField(const uint8* d, uint32 size, uint32 target, uint64& out) {
        uint32 pos = 0;
        while (pos < size) {
            uint64 tag;
            if (!ReadVarint(d, size, pos, tag)) return false;
            const uint32 field   = static_cast<uint32>(tag >> 3);
            const uint32 wireType = static_cast<uint32>(tag & 7);
            if (field == target && wireType == 0)
                return ReadVarint(d, size, pos, out);

            switch (wireType) {
            case 0: { uint64 tmp; if (!ReadVarint(d, size, pos, tmp)) return false; break; }
            case 1: if (pos + 8 > size) return false; pos += 8; break;
            case 5: if (pos + 4 > size) return false; pos += 4; break;
            case 2: {
                uint64 len;
                if (!ReadVarint(d, size, pos, len)) return false;
                if (pos + len > size) return false;
                pos += static_cast<uint32>(len);
                break;
            }
            default: return false;   // groups (3/4) — bail
            }
        }
        return false;
    }

    // appid lives in field 1 of every Cloud.* request except
    // ClientCommitFileUpload, where it is field 2 (mirrors CloudRedirect's
    // CloudRpcUtils::ExtractAppId).
    static uint32 ExtractAppId(const char* jobName, const uint8* body, uint32 cbBody) {
        uint32 fieldNum = 1;
        if (std::strcmp(jobName, "Cloud.ClientCommitFileUpload#1") == 0)
            fieldNum = 2;
        uint64 v = 0;
        if (FindVarintField(body, cbBody, fieldNum, v))
            return static_cast<uint32>(v);
        return 0;
    }

    // Returns true when CloudRedirect handled the request — the caller must
    // then suppress the outbound frame.
    bool HandleSend(const char* jobName,
                    const uint8* pBody, uint32 cbBody,
                    const uint8* pHdr, uint32 cbHdr)
    {
        if (!CloudRedirectHost::IsActive()) return false;

        CMsgProtoBufHeader reqHdr;
        if (!reqHdr.ParseFromArray(pHdr, cbHdr)) return false;
        if (reqHdr.has_steamid() && reqHdr.steamid())
            g_localSteamId = reqHdr.steamid();

        const uint32 appId = ExtractAppId(jobName, pBody, cbBody);
        if (appId == 0 || !CloudRedirectHost::IsApp(appId)) return false;

        const uint32 accountId = static_cast<uint32>(g_localSteamId & 0xFFFFFFFFull);

        static thread_local uint8 respBuf[kMaxBodySize];
        uint32  respLen  = 0;
        int32_t eresult  = 2;   // EResult::Fail
        if (!CloudRedirectHost::HandleCloudRpc(jobName, appId, accountId,
                                               pBody, cbBody,
                                               respBuf, static_cast<uint32_t>(sizeof(respBuf)),
                                               &respLen, &eresult)) {
            return false;   // not a namespace app / unrecognised — let it pass through
        }

        // Build the 147 ServiceMethodResponse correlated to the request job.
        CMsgProtoBufHeader respHdr;
        if (reqHdr.has_jobid_source()) respHdr.set_jobid_target(reqHdr.jobid_source());
        respHdr.set_eresult(eresult);
        respHdr.set_target_job_name(jobName);

        const uint32 cbRespHdr = static_cast<uint32>(respHdr.ByteSizeLong());
        const uint32 total     = sizeof(MsgHdr) + cbRespHdr + respLen;
        if (cbRespHdr > kMaxHdrSize || respLen > kMaxBodySize || total > kMaxPacketSize) {
            // Can't deliver a response this big — fall through so Steam errors
            // normally instead of leaving the job hung.
            LOG_NETPACKET_WARN("Cloud: {} response too large ({} bytes), passing through",
                               jobName, total);
            return false;
        }

        std::vector<uint8> pkt(total);
        auto* mhdr = reinterpret_cast<MsgHdr*>(pkt.data());
        mhdr->eMsg = static_cast<EMsg>(
            static_cast<uint32>(k_EMsgServiceMethodResponse) | kMsgHdrProtoFlag);
        mhdr->headerLength = cbRespHdr;
        if (!respHdr.SerializeToArray(pkt.data() + sizeof(MsgHdr), cbRespHdr))
            return false;
        if (respLen)
            memcpy(pkt.data() + sizeof(MsgHdr) + cbRespHdr, respBuf, respLen);

        {
            std::lock_guard lk(g_queueMutex);
            if (g_pending.size() < 64)
                g_pending.push_back(std::move(pkt));
        }
        LOG_NETPACKET_DEBUG("Cloud: handled {} app={} -> queued {}-byte response (eresult={})",
                            jobName, appId, total, eresult);
        return true;
    }

    // Deliver any queued cloud responses by borrowing the carrier packet for
    // one oRecvPkt call each (same trick as RichPresence::TryInject). Runs on
    // the network thread from inside the RecvPkt hook.
    void Drain(void* pThis, CNetPacket* pCarrier,
               bool (*invokeOriginal)(void*, CNetPacket*))
    {
        for (;;) {
            std::vector<uint8> pkt;
            {
                std::lock_guard lk(g_queueMutex);
                if (g_pending.empty()) return;
                pkt = std::move(g_pending.front());
                g_pending.pop_front();
            }

            uint8* origData = NetPkt::Data(pCarrier);
            const uint32 origSize = NetPkt::Size(pCarrier);
            NetPkt::Data(pCarrier) = pkt.data();
            NetPkt::Size(pCarrier) = static_cast<uint32>(pkt.size());
            invokeOriginal(pThis, pCarrier);
            NetPkt::Data(pCarrier) = origData;
            NetPkt::Size(pCarrier) = origSize;
            LOG_NETPACKET_DEBUG("Cloud: delivered {}-byte response", pkt.size());
        }
    }

} // namespace Hooks_NetPacket_Cloud


// ════════════════════════════════════════════════════════════════
//  Legacy third-party CD key ("Updating product key")
//
//  k_EMsgClientGetLegacyGameKey (730) is a non-proto STRUCT message, so it
//  never reaches the proto SendJob/RecvJob path (UnpackRaw bails on the missing
//  proto flag). We catch the outbound request straight off the send hook,
//  answer it locally with a resolved key, suppress the real send, and deliver
//  the synthesized 785 response from the RecvPkt hook — the exact "answered
//  locally" trick Hooks_NetPacket_Cloud uses.
// ════════════════════════════════════════════════════════════════
namespace Hooks_NetPacket_LegacyKey {

    std::mutex                     g_queueMutex;
    std::deque<std::vector<uint8>> g_pending;   // ready-to-inject 785 struct frames

    // Returns true when we answered the request locally — the caller must then
    // suppress the outbound frame.
    bool HandleSend(const uint8* pubData, uint32 cubData) {
        if (cubData < sizeof(ExtendedMsgHdr) + sizeof(MsgClientGetLegacyGameKey))
            return false;

        const auto* reqHdr  = reinterpret_cast<const ExtendedMsgHdr*>(pubData);
        const auto* reqBody = reinterpret_cast<const MsgClientGetLegacyGameKey*>(
                                  pubData + sizeof(ExtendedMsgHdr));
        const AppId_t appId     = reqBody->m_unAppId;
        const uint32  accountId = static_cast<uint32>(reqHdr->m_ulSteamID & 0xFFFFFFFFull);

        std::optional<std::string> key = LegacyCDKey::Resolve(appId, accountId);
        if (!key) return false;   // not a managed app — let Steam's real flow run

        // Steam stores the legacy key as a NUL-terminated string; length counts
        // the terminator. (One runtime-verify point — see plan.)
        const uint32 cchKey = static_cast<uint32>(key->size()) + 1;
        const uint32 total  = sizeof(ExtendedMsgHdr)
                            + sizeof(MsgClientGetLegacyGameKeyResponse) + cchKey;
        if (total > kMaxPacketSize) {
            LOG_NETPACKET_WARN("LegacyKey: app={} response too large ({} bytes), passing through",
                               appId, total);
            return false;
        }

        std::vector<uint8> pkt(total);
        auto* rh = reinterpret_cast<ExtendedMsgHdr*>(pkt.data());
        *rh = *reqHdr;                                            // keep version/canary/steamid/session
        rh->eMsg          = k_EMsgClientGetLegacyGameKeyResponse; // non-proto (flag stays clear)
        rh->m_JobIDTarget = reqHdr->m_JobIDSource;               // correlate response to request
        rh->m_JobIDSource = k_GIDNil;

        auto* rb = reinterpret_cast<MsgClientGetLegacyGameKeyResponse*>(
                       pkt.data() + sizeof(ExtendedMsgHdr));
        rb->m_unAppId = appId;
        rb->m_eResult = k_EResultOK;
        rb->m_cchKey  = cchKey;
        memcpy(pkt.data() + sizeof(ExtendedMsgHdr) + sizeof(MsgClientGetLegacyGameKeyResponse),
               key->c_str(), cchKey);                             // includes the NUL

        bool queued = false;
        {
            std::lock_guard lk(g_queueMutex);
            queued = NetPacketLogic::TryQueueReply(g_pending, std::move(pkt),
                                                   NetPacketLogic::kMaxPendingLegacyKeys);
        }
        if (!queued) {
            LOG_NETPACKET_WARN("LegacyKey: app={} reply queue full, request goes to Steam", appId);
            return false;
        }
        LOG_NETPACKET_DEBUG("LegacyKey: app={} answered locally ({} bytes)", appId, total);
        return true;
    }

    // Deliver queued responses by borrowing the carrier packet for one oRecvPkt
    // call each — identical to Hooks_NetPacket_Cloud::Drain. Runs on the network
    // thread from inside the RecvPkt hook.
    void Drain(void* pThis, CNetPacket* pCarrier,
               bool (*invokeOriginal)(void*, CNetPacket*))
    {
        for (;;) {
            std::vector<uint8> pkt;
            {
                std::lock_guard lk(g_queueMutex);
                if (g_pending.empty()) return;
                pkt = std::move(g_pending.front());
                g_pending.pop_front();
            }

            uint8* origData = NetPkt::Data(pCarrier);
            const uint32 origSize = NetPkt::Size(pCarrier);
            NetPkt::Data(pCarrier) = pkt.data();
            NetPkt::Size(pCarrier) = static_cast<uint32>(pkt.size());
            invokeOriginal(pThis, pCarrier);
            NetPkt::Data(pCarrier) = origData;
            NetPkt::Size(pCarrier) = origSize;
            LOG_NETPACKET_DEBUG("LegacyKey: delivered {}-byte response", pkt.size());
        }
    }

} // namespace Hooks_NetPacket_LegacyKey


// ════════════════════════════════════════════════════════════════
//  Dispatch
// ════════════════════════════════════════════════════════════════
namespace {

    bool SendServiceJob(const char* targetJobName,
                        const uint8* pBody, uint32 cbBody,
                        const uint8* pHdr, uint32 cbHdr)
    {
        LOG_NETPACKET_DEBUG("Send target_job_name: {}", targetJobName);

        // Steam Cloud save redirection: hand every "Cloud.*" request to
        // CloudRedirect. If it answers, suppress the outbound frame (the
        // synthesized response is delivered from the RecvPkt hook).
        // ExitSyncDone/ConflictResolution are notifications that must reach
        // Steam's internal cloud state machine untouched.
        if (std::strncmp(targetJobName, "Cloud.", 6) == 0) {
            if (std::strcmp(targetJobName, "Cloud.SignalAppExitSyncDone#1") == 0 ||
                std::strcmp(targetJobName, "Cloud.ClientConflictResolution#1") == 0)
                return false;
            // Only swallow the request if the answer can be delivered: Drain()
            // runs from the RecvPkt hook, which touches no packet until the
            // CNetPacket layout is known -- suppressing the send before then
            // would leave the job waiting forever on a reply that never comes.
            if (!NetPkt::IsResolved()) return false;
            if (Hooks_NetPacket_Cloud::HandleSend(targetJobName, pBody, cbBody, pHdr, cbHdr))
                g_SuppressSend = true;
            return false;   // never body-replace a cloud frame
        }

        switch (Fnv1aHash(targetJobName)) {

        case HASH_JOB_GetUserStats:
            return Hooks_NetPacket_UserStats::HandleSend_GetUserStats(pBody, cbBody, pHdr, cbHdr);

        case HASH_JOB_GetManifestRequestCode:
            return Hooks_NetPacket_Manifest::HandleSend(pBody, cbBody, pHdr, cbHdr);

        case HASH_JOB_GetGameAchievements:
            Hooks_NetPacket_UserStats::HandleSend_GetGameAchievements(pBody, cbBody, pHdr, cbHdr);
            return false;

        case HASH_JOB_GetUserAchievements:
            Hooks_NetPacket_UserStats::HandleSend_GetUserAchievements(pBody, cbBody, pHdr, cbHdr);
            return false;

        // ---- add new 151 service methods here ----
        }
        return false;
    }

    void SendJob(EMsg eMsg, const uint8* pBody, uint32 cbBody,
                 const uint8* pHdr, uint32 cbHdr)
    {
        g_NeedReplaceSend = false;
        g_SuppressSend    = false;

        LOG_NETPACKET_DEBUG("Send eMsg {}({}) (cbBody={}, cbHdr={})",
                        MsgName(eMsg), static_cast<uint32>(eMsg), cbBody, cbHdr);

        switch (eMsg) {

        case k_EMsgServiceMethodCallFromClient: {   // 151
            // Keep one real header as a template for originated requests.
            Hooks_NetPacket_ManifestProbe::CaptureContext(nullptr, nullptr, pHdr, cbHdr);
            CMsgProtoBufHeader hdr;
            if (hdr.ParseFromArray(pHdr, cbHdr) && hdr.has_target_job_name()) {
                g_NeedReplaceSend = SendServiceJob(hdr.target_job_name().c_str(), pBody, cbBody, pHdr, cbHdr);
            }
            return;
        }

        case k_EMsgClientPICSProductInfoRequest:     // 8903
            g_NeedReplaceSend = Hooks_NetPacket_AccessToken::HandleSend(pBody, cbBody);
            return;

        case k_EMsgClientGamesPlayed:                 // 742
        case k_EMsgClientGamesPlayedWithDataBlob:     // 5410
            g_NeedReplaceSend = Hooks_NetPacket_OnlineFix::HandleSend(pBody, cbBody, pHdr, cbHdr);
            return;

        case k_EMsgClientRichPresenceUpload:           // 7501
            Hooks_NetPacket_RichPresence::TrackRPSend(pBody, cbBody);
            return;

        case k_EMsgClientGetUserStats:               // 818
            g_NeedReplaceSend = Hooks_NetPacket_UserStats::HandleSend_ClientGetUserStats(pBody, cbBody);
            return;

        case k_EMsgClientStoreUserStats2: {         // 5466
            AppId_t appId = Hooks_NetPacket_RichPresence::GetPlayingAppId();
            if (appId != 0)
                CloudRedirectHost::NotifyStatsStored(appId);
            return;
        }

        default:
            return;
        }
    }

    void RecvServiceJob(const char* targetJobName,
                        const uint8* pBody, uint32 cbBody,
                        const uint8* pHdr, uint32 cbHdr)
    {
        LOG_NETPACKET_DEBUG("Recv target_job_name: {}", targetJobName);
        g_NeedReplaceBody = false;
        g_NeedReplaceHdr  = false;

        switch (Fnv1aHash(targetJobName)) {

        case HASH_JOB_GetUserStats:
            Hooks_NetPacket_UserStats::HandleRecv_GetUserStatsResponse(pHdr, cbHdr, pBody, cbBody);
            return;

        case HASH_JOB_GetManifestRequestCode:
            // Replies to our own originated requests are consumed here; the
            // normal handler would ignore them anyway, but this keeps the two
            // paths from ever having to reason about each other.
            if (Hooks_NetPacket_ManifestProbe::HandleRecv(pBody, cbBody, pHdr, cbHdr))
                return;
            Hooks_NetPacket_Manifest::HandleRecv(pBody, cbBody, pHdr, cbHdr);
            return;

        case HASH_JOB_GetGameAchievements:
            Hooks_NetPacket_UserStats::HandleRecv_GetGameAchievementsResponse(pHdr, cbHdr, pBody, cbBody);
            return;

        case HASH_JOB_GetUserAchievements:
            Hooks_NetPacket_UserStats::HandleRecv_GetUserAchievementsResponse(pHdr, cbHdr, pBody, cbBody);
            return;

        // ---- add new 147 service methods here ----
        }
    }

    void RecvJob(EMsg eMsg, const uint8* pBody, uint32 cbBody,
                 const uint8* pHdr, uint32 cbHdr)
    {
        g_NeedReplaceBody = false;
        g_NeedReplaceHdr  = false;

        if(eMsg == k_EMsgMulti) {
            LOG_NETPACKET_TRACE("Received k_EMsgMulti, skipping dispatch");
            return;
        }
        LOG_NETPACKET_DEBUG("Recv eMsg {}({}) (cbBody={}, cbHdr={})",
                        MsgName(eMsg), static_cast<uint32>(eMsg), cbBody, cbHdr);

        switch (eMsg) {

        case k_EMsgServiceMethodResponse: {     // 147
            CMsgProtoBufHeader hdr;
            if (hdr.ParseFromArray(pHdr, cbHdr) && hdr.has_target_job_name())
                RecvServiceJob(hdr.target_job_name().c_str(), pBody, cbBody, pHdr, cbHdr);
            return;
        }

        // migrated to IPC Layer Hooks_IPC_ISteamUser::GetEncryptedAppTicketResponse
        // case k_EMsgClientRequestEncryptedAppTicketResponse:     // 5527
        //     Hooks_NetPacket_ETicket::HandleEncryptedAppTicketResponse(pBody, cbBody);
        //     return;

        case k_EMsgClientPICSProductInfoResponse:  // 8904, diagnostics only
            Hooks_NetPacket_AccessToken::HandleRecvProductInfo(pBody, cbBody);
            return;

        case k_EMsgClientPICSAccessTokenResponse:  // 8906, diagnostics only
            Hooks_NetPacket_AccessToken::HandleRecvAccessTokens(pBody, cbBody);
            return;

        case k_EMsgClientGetUserStatsResponse:     // 819
            g_NeedReplaceBody = Hooks_NetPacket_UserStats::HandleRecv_ClientGetUserStatsResponse(
                pBody, cbBody);
            return;

        case k_EMsgClientPersonaState:                 // 766
            g_NeedReplaceBody = Hooks_NetPacket_RichPresence::HandleRecv(pBody, cbBody, pHdr, cbHdr);
            return;

        case k_EMsgClientGetAppOwnershipTicketResponse:   // 858
            Hooks_NetPacket_OwnershipTicket::HandleRecv(pBody, cbBody);
            return;

        case k_EMsgClientLicenseList:                     // 780
            Hooks_NetPacket_Licenses::HandleRecv(pBody, cbBody);
            return;

        default:
            return;
        }
    }

    // ════════════════════════════════════════════════════════════
    //  Hooks
    // ════════════════════════════════════════════════════════════

    HOOK_FUNC(BBuildAndAsyncSendFrame, bool,
              void* pObject, EWebSocketOpCode eWebSocketOpCode,
              uint8* pubData, uint32 cubData)
    {
        if (eWebSocketOpCode != k_eWebSocketOpCode_Binary)
            return oBBuildAndAsyncSendFrame(pObject, eWebSocketOpCode, pubData, cubData);

        // The connection object is only ever visible here, and originating a
        // request needs it. Captured on every binary frame so it tracks a
        // reconnect rather than going stale.
        Hooks_NetPacket_ManifestProbe::CaptureContext(
            pObject, oBBuildAndAsyncSendFrame, nullptr, 0);

        // Legacy CD-key request (EMsg 730) is a non-proto struct message that
        // UnpackRaw skips. Intercept it here: if we answer it locally, suppress
        // the real send (the 785 response is delivered from the RecvPkt hook).
        // As with the cloud path: the reply is delivered by Drain() from the
        // RecvPkt hook, which is inert until the packet layout is identified,
        // so let the request go out normally until then -- otherwise the
        // "Updating product key" dialog waits on a reply that never arrives.
        if (cubData >= sizeof(ExtendedMsgHdr) && NetPkt::IsResolved()) {
            const uint32 rawEMsg = *reinterpret_cast<const uint32*>(pubData);
            if (!(rawEMsg & kMsgHdrProtoFlag) &&
                static_cast<EMsg>(rawEMsg) == k_EMsgClientGetLegacyGameKey &&
                Hooks_NetPacket_LegacyKey::HandleSend(pubData, cubData)) {
                return true;   // answered locally; report success so Steam treats it as sent
            }
        }

        EMsg eMsg;
        const uint8 *pHdr, *pBody;
        uint32 cbHdr, cbBody;
        bool result;
        if (UnpackRaw(pubData, cubData, eMsg, pHdr, cbHdr, pBody, cbBody)) {
            SendJob(eMsg, pBody, cbBody, pHdr, cbHdr);

            if (g_SuppressSend) {
                // CloudRedirect answered this RPC locally; do not forward to
                // Valve. Report success so Steam treats the frame as sent.
                return true;
            }

            if (g_NeedReplaceSend) {
                uint32 newSize = 0;
                uint8* buf = ReplaceSendPacket(pubData, cbHdr, pHdr,
                                               g_SendNewBody, g_cbSendNewBody, &newSize);
                result = buf
                    ? oBBuildAndAsyncSendFrame(pObject, eWebSocketOpCode, buf, newSize)
                    : oBBuildAndAsyncSendFrame(pObject, eWebSocketOpCode, pubData, cubData);
            } else {
                result = oBBuildAndAsyncSendFrame(pObject, eWebSocketOpCode, pubData, cubData);
            }
        } else {
            result = oBBuildAndAsyncSendFrame(pObject, eWebSocketOpCode, pubData, cubData);
        }

        return result;
    }

    // ── CNetPacket layout gate ──────────────────────────────────
    NetPacketLogic::LayoutResolver g_LayoutResolver;

    // True once the CNetPacket layout is known -- possibly latched by this
    // very packet. False means: hand the packet back untouched.
    bool EnsurePacketLayout(const CNetPacket* pPacket)
    {
        if (NetPkt::IsResolved()) return true;
        if (NetPkt::IsDisabled()) return false;

        using Outcome = NetPacketLogic::LayoutResolver::Outcome;
        const auto step = g_LayoutResolver.Observe(
            NetPacketLogic::MatchingLayouts(pPacket, &OSTPlatform::Memory::IsReadable));

        switch (step.outcome) {
        case Outcome::Latched:
            NetPkt::Latch(step.dataOff);
            LOG_NETPACKET_INFO("CNetPacket layout = {} (m_pubData +0x{:X}, m_cubData +0x{:X}), "
                               "confirmed on two consecutive packets after {} attempt(s)",
                               NetPkt::LayoutName(step.dataOff), step.dataOff,
                               step.dataOff + NetPkt::kSizeAfterData, step.attempts);
            return true;
        case Outcome::Disabled:
            NetPkt::Disable();
            if (step.attempts == NetPacketLogic::LayoutResolver::kMaxAttempts + 1) {
                LOG_NETPACKET_ERROR(
                    "CNetPacket layout unidentified after {} packets - netpacket features "
                    "disabled for this session (no field will be touched). The client's "
                    "layout matches no known candidate; add one to NetPkt::kLayouts.",
                    NetPacketLogic::LayoutResolver::kMaxAttempts);
            }
            return false;
        case Outcome::NoMatch:     // nothing matched -- likely a non-proto frame
        case Outcome::Ambiguous:   // several matched -- standing agreement dropped
        case Outcome::Awaiting:    // one matched -- waiting for a confirming packet
            LOG_NETPACKET_TRACE("CNetPacket probe: outcome={} candidate=+0x{:X} attempt={}",
                                static_cast<int>(step.outcome), step.dataOff, step.attempts);
            return false;
        }
        return false;
    }

    HOOK_FUNC(RecvPkt, void*, void* pThis, CNetPacket* pPacket)
    {
        // Identify the packet layout before anything reads or writes a field.
        //
        // Must stay ahead of TryInject/Drain: they overwrite the data pointer
        // and size with our own buffers, so probing afterwards would measure
        // whichever offset had been guessed. Until the layout is known the
        // packet goes back untouched, so no field is ever accessed at an
        // unverified offset.
        //
        // Cost: the packets seen before the latch pass through unprocessed --
        // in practice the first proto message of the session, usually
        // ClientLogOnResponse, which RecvJob does not handle. Injections and
        // queued responses are delayed, not dropped.
        if (!pPacket || !EnsurePacketLayout(pPacket)) return oRecvPkt(pThis, pPacket);

        Hooks_NetPacket_RichPresence::TryInject(
            pThis, pPacket,
            [](void* pT, CNetPacket* pP) -> bool { return oRecvPkt(pT, pP) != nullptr; });

        Hooks_NetPacket_Cloud::Drain(
            pThis, pPacket,
            [](void* pT, CNetPacket* pP) -> bool { return oRecvPkt(pT, pP) != nullptr; });

        Hooks_NetPacket_LegacyKey::Drain(
            pThis, pPacket,
            [](void* pT, CNetPacket* pP) -> bool { return oRecvPkt(pT, pP) != nullptr; });

        Hooks_NetPacket_UserStats::DrainAchievements(
            pThis, pPacket,
            [](void* pT, CNetPacket* pP) -> bool { return oRecvPkt(pT, pP) != nullptr; });

        EMsg eMsg;
        const uint8 *pBody, *pHdr;
        uint32 cbBody, cbHdr;
        if (UnpackRaw(NetPkt::Data(pPacket), NetPkt::Size(pPacket),
                     eMsg, pHdr, cbHdr, pBody, cbBody)) {
            g_ResizedInPlace = false;
            RecvJob(eMsg, pBody, cbBody, pHdr, cbHdr);

            if (g_ResizedInPlace && g_NeedReplaceHdr) {
                // Body shrunk in-place + header changed -> full replace via pool
                ReplaceRecvPacket(pPacket,
                    g_NewHdr, g_cbNewHdr,
                    pBody, g_NewBodySize);
            } else if (g_ResizedInPlace) {
                NetPkt::Size(pPacket) = sizeof(MsgHdr) + cbHdr + g_NewBodySize;
            } else if (g_NeedReplaceHdr || g_NeedReplaceBody) {
                ReplaceRecvPacket(pPacket,
                    g_NeedReplaceHdr  ? g_NewHdr  : pHdr,
                    g_NeedReplaceHdr  ? g_cbNewHdr : cbHdr,
                    g_NeedReplaceBody ? g_NewBody : pBody,
                    g_NeedReplaceBody ? g_cbNewBody : cbBody);
            }
        }

        return oRecvPkt(pThis, pPacket);
    }

} // anonymous namespace


namespace Hooks_NetPacket {
    void Install() {
        RESOLVE_C(PchMsgNameFromEMsg);
        HOOK_BEGIN();
        INSTALL_HOOK_C(BBuildAndAsyncSendFrame);
        INSTALL_HOOK_C(RecvPkt);
        HOOK_END();
    }

    void Uninstall() {
        UNHOOK_BEGIN();
        UNINSTALL_HOOK(BBuildAndAsyncSendFrame);
        UNINSTALL_HOOK(RecvPkt);
        UNHOOK_END();
    }

    // Originates a GetManifestRequestCode call instead of waiting for Steam
    // to ask (see Hooks_NetPacket_ManifestProbe above). A future holding 0
    // means the request failed, was refused by Steam, or timed out.
    // No caller in this fork yet gates this on [donate] -- ManifestDonor
    // (the only intended caller) checks Config::GetDonateSettings().enabled
    // itself before ever reaching here.
    std::future<uint64_t> RequestManifestCode(AppId_t appId, uint32_t depotId, uint64_t gid) {
        return Hooks_NetPacket_ManifestProbe::Request(appId, depotId, gid);
    }

    // Resolves (with 0) the requests Steam never answered. Request() sweeps them too, but a
    // caller blocked on one future never makes that next request.
    void ExpireStaleManifestRequests() {
        std::lock_guard<std::mutex> lock(Hooks_NetPacket_ManifestProbe::g_Mutex);
        Hooks_NetPacket_ManifestProbe::ExpireStale();
    }
}

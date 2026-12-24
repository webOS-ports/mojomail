// @@@LICENSE
//
//      Copyright (c) 2024 Herman van Hazendonk <github.com@herrie.org>
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// LICENSE@@@

#include "EasBusDispatcher.h"
#include "EasClient.h"
#include "EasOAuth.h"
#include "data/EasAccount.h"
#include "CommonErrors.h"
#include <curl/curl.h>
#include <strings.h>
#include <cstdio>
#include <cstdarg>
#include <string>

MojLogger EasBusDispatcher::s_log("com.palm.eas.dispatcher");

// TEMP file-based diagnostics: MojLog isn't reaching pmlog and dbus-activated
// instances lose stderr, so append to a file we can always read back.
static void EasDbg(const char* fmt, ...)
{
    FILE* f = fopen("/tmp/eas-dbg.txt", "a");
    if (!f) return;
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f);
    fclose(f);
}

namespace {

// Pull a non-empty string field out of a MojObject (returns false if absent/empty).
bool GetStr(const MojObject& obj, const MojChar* key, std::string& out)
{
    MojString s;
    bool found = false;
    if (obj.get(key, s, found) == MojErrNone && found && s.length() > 0) {
        out = s.data();
        return true;
    }
    return false;
}

// Capture the X-MS-Location header (O365 regional-routing redirect on a 451).
struct ProbeCtx { std::string location; };
size_t ProbeHeaderCb(char* buf, size_t sz, size_t n, void* up)
{
    size_t total = sz * n;
    ProbeCtx* ctx = static_cast<ProbeCtx*>(up);
    if (total >= 14 && strncasecmp(buf, "X-MS-Location:", 14) == 0) {
        std::string v(buf + 14, total - 14);
        size_t a = v.find_first_not_of(" \t");
        size_t b = v.find_last_not_of(" \t\r\n");
        if (a != std::string::npos && b != std::string::npos) {
            ctx->location = v.substr(a, b - a + 1);
        }
    }
    return total;
}

// Synchronous authenticated OPTIONS probe against the EAS endpoint, following one
// O365 X-MS-Location (451) redirect. Auth comes from account.ApplyCurlAuth() (Basic
// now, Bearer once OAuth lands). Returns HTTP status, or 0 on transport error.
long EasValidateProbe(const EasAccount& account, std::string& serverUsed, std::string& errMsg)
{
    std::string url = account.GetServerUrl();
    if (url.empty()) { errMsg = "no server URL"; return 0; }
    if (url.find("://") == std::string::npos) { url = "https://" + url; }
    if (url.find("/Microsoft-Server-ActiveSync") == std::string::npos) {
        if (url[url.size() - 1] != '/') { url += "/"; }
        url += "Microsoft-Server-ActiveSync";
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        CURL* curl = curl_easy_init();
        if (!curl) { errMsg = "curl init failed"; return 0; }

        ProbeCtx ctx;
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "OPTIONS");
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
        // CURL_CA_BUNDLE/SSL_CERT_FILE env vars are read by the `curl` CLI tool, NOT
        // by libcurl when used as a library — must set CAINFO explicitly or peer
        // verification setup can misbehave with no compiled-in default trust store.
        curl_easy_setopt(curl, CURLOPT_CAINFO, "/etc/ssl/certs/ca-certificates.crt");
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, ProbeHeaderCb);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ctx);

        struct curl_slist* headers = NULL;
        headers = curl_slist_append(headers, "User-Agent: webOS-EAS/3.0 (mojomail-legacy-eas)");
        account.ApplyCurlAuth(curl, &headers);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

        CURLcode res = curl_easy_perform(curl);
        long httpCode = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        serverUsed = url;

        if (res != CURLE_OK) { errMsg = curl_easy_strerror(res); return 0; }

        if (httpCode == 451 && !ctx.location.empty() && attempt == 0) {
            url = ctx.location;   // follow O365 regional redirect once
            continue;
        }
        return httpCode;
    }
    return 0;
}

} // namespace

const MojChar* const EasBusDispatcher::ServiceName = "com.palm.eas";

// Luna service method table
const MojService::CategoryHandler::Method EasBusDispatcher::s_methods[] = {
    { "accountCreated", (Callback)&EasBusDispatcher::AccountCreated },
    { "accountDeleted", (Callback)&EasBusDispatcher::AccountDeleted },
    { "accountUpdated", (Callback)&EasBusDispatcher::AccountUpdated },
    { "accountEnabled", (Callback)&EasBusDispatcher::AccountEnabled },
    { "syncAccount", (Callback)&EasBusDispatcher::SyncAccount },
    { "syncFolder", (Callback)&EasBusDispatcher::SyncFolder },
    { "validateAccount", (Callback)&EasBusDispatcher::ValidateAccount },
    { "autoDiscover", (Callback)&EasBusDispatcher::AutoDiscover },
    { "getAuthorizeUrl", (Callback)&EasBusDispatcher::GetAuthorizeUrl },
    { "exchangeCode", (Callback)&EasBusDispatcher::ExchangeCode },
    { "downloadAttachment", (Callback)&EasBusDispatcher::DownloadAttachment },
    { "moveEmail", (Callback)&EasBusDispatcher::MoveEmail },
    { "deleteEmail", (Callback)&EasBusDispatcher::DeleteEmail },
    { "sendMail", (Callback)&EasBusDispatcher::SendMail },
    { "meetingResponse", (Callback)&EasBusDispatcher::MeetingResponse },
    { "searchGal", (Callback)&EasBusDispatcher::SearchGal },
    { "ping", (Callback)&EasBusDispatcher::Ping },
    { "status", (Callback)&EasBusDispatcher::Status },
    { "createBridgeAccount", (Callback)&EasBusDispatcher::CreateBridgeAccount },
    { NULL, NULL }
};

EasBusDispatcher::EasBusDispatcher(MojLunaService& service,
                                   boost::shared_ptr<DatabaseInterface> dbInterface)
    : m_service(service)
    , m_dbInterface(dbInterface)
    , m_log(s_log)
    , m_createAccountSlot(this, &EasBusDispatcher::CreateAccountResponse)
{
    MojLogTrace(m_log);
}

EasBusDispatcher::~EasBusDispatcher()
{
    MojLogTrace(m_log);
}

MojErr EasBusDispatcher::open()
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "Opening EAS bus dispatcher");

    // Add methods to the service
    MojErr err = addMethods(s_methods);
    EasDbg("dispatcher open(): addMethods err=%d", (int)err);
    MojErrCheck(err);

    // SELFTEST: is get(key, MojObject&) usable at all in this binary? (isolates
    // ABI mismatch vs a payload-specific problem for the ValidateAccount crash)
    {
        MojObject t;
        (void)t.fromJson("{\"a\":{\"b\":1},\"s\":\"hi\"}");
        EasDbg("SELFTEST fromJson done");
        MojObject sub;
        bool f = t.get("a", sub);
        EasDbg("SELFTEST get(MojObject&) survived found=%d", (int)f);
        MojString sv; bool sf = false;
        (void)t.get("s", sv, sf);
        EasDbg("SELFTEST get(MojString&) survived found=%d val=%s", (int)sf, sf ? sv.data() : "?");
    }

    return MojErrNone;
}

MojErr EasBusDispatcher::close()
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "Closing EAS bus dispatcher");

    // Clean up all clients
    m_clients.clear();

    return MojErrNone;
}

MojRefCountedPtr<EasClient> EasBusDispatcher::GetOrCreateClient(const MojObject& accountId)
{
    MojLogTrace(m_log);

    std::map<MojObject, MojRefCountedPtr<EasClient> >::iterator it = m_clients.find(accountId);
    if (it != m_clients.end()) {
        return it->second;
    }

    // Create new client for this account
    MojRefCountedPtr<EasClient> client(
        new EasClient(&m_service, this, accountId, m_dbInterface));

    m_clients[accountId] = client;
    return client;
}

void EasBusDispatcher::RemoveClient(const MojObject& accountId)
{
    MojLogTrace(m_log);
    m_clients.erase(accountId);
}

MojErr EasBusDispatcher::AccountCreated(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "AccountCreated called");

    MojObject accountId;
    if (!payload.get("accountId", accountId)) {
        MojLogError(m_log, "AccountCreated: no accountId in payload");
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    // Get or create client for this account.
    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);

    // The Accounts framework hands us the account config + credentials here on
    // first login (same shape validateAccount accepts). When present, seed the
    // state machine directly so the very first OPTIONS/Provision/FolderSync
    // carries the server + bearer token — otherwise GetAccountFromDatabase would
    // find no record and start from a blank account with no token.
    MojObject config, creds;
    bool haveConfig = payload.get("config", config);
    bool haveCreds  = payload.get("credentials", creds);

    std::string server, username, domain, password, email, accessToken, refreshToken;
    (void)haveConfig;
    (void)(GetStr(payload, "serverUrl", server) || GetStr(payload, "server", server) ||
           GetStr(payload, "url", server)       || GetStr(payload, "hostname", server) ||
           GetStr(config,  "serverUrl", server) || GetStr(config,  "server", server) ||
           GetStr(config,  "url", server)       || GetStr(config,  "hostname", server));
    (void)(GetStr(payload, "username", username) || GetStr(payload, "user", username) ||
           GetStr(config,  "username", username) || GetStr(creds,   "username", username));
    (void)(GetStr(payload, "domain", domain) || GetStr(config, "domain", domain));
    (void)(GetStr(payload, "password", password) || GetStr(creds, "password", password) ||
           GetStr(config,  "password", password));
    (void)(GetStr(payload, "email", email) || GetStr(config, "email", email) ||
           GetStr(payload, "emailAddress", email) || GetStr(config, "emailAddress", email));
    if (username.empty()) { username = email; }

    MojObject credsCommon;
    bool haveCredsCommon = creds.get("common", credsCommon);
    MojInt64 tokenExpiry = 0;
    (void)(GetStr(payload, "accessToken", accessToken) || GetStr(config, "accessToken", accessToken) ||
           GetStr(credsCommon, "accessToken", accessToken));
    (void)(GetStr(payload, "refreshToken", refreshToken) || GetStr(config, "refreshToken", refreshToken) ||
           GetStr(credsCommon, "refreshToken", refreshToken));
    if (haveCredsCommon) { credsCommon.get("expiry", tokenExpiry); }

    // O365 modern auth always talks to outlook.office365.com; default the server
    // when the OAuth path didn't carry one (mirrors ValidateAccount).
    if (server.empty() && !accessToken.empty()) {
        server = "https://outlook.office365.com";
    }

    // DeviceId and DeviceType are mandatory EAS query parameters
    // (?Cmd=...&DeviceId=&DeviceType= is rejected by Exchange). Take them from
    // the payload/config if supplied, otherwise derive a stable per-account
    // DeviceId (same value every refresh so Exchange sees one device, not many)
    // and default the type.
    std::string deviceId, deviceType;
    (void)(GetStr(payload, "deviceId", deviceId) || GetStr(config, "deviceId", deviceId));
    (void)(GetStr(payload, "deviceType", deviceType) || GetStr(config, "deviceType", deviceType));
    if (deviceId.empty()) {
        MojString accIdStr;
        accountId.stringValue(accIdStr);
        deviceId = "LUNEOS";
        for (const char* p = accIdStr.data(); p && *p; ++p) {
            if (isalnum((unsigned char)*p)) deviceId += (char)toupper((unsigned char)*p);
        }
        if (deviceId.size() > 32) deviceId.resize(32);   // EAS DeviceId <= 32 chars
    }
    if (deviceType.empty()) { deviceType = "LuneOS"; }

    // Exchange Online is the only server this modern-auth transport talks to;
    // default it when the onCreate config didn't carry one.
    if (server.empty()) {
        server = "https://outlook.office365.com";
    }

    boost::shared_ptr<EasAccount> account(new EasAccount());
    account->SetAccountId(accountId);
    account->SetServerUrl(server);
    account->SetUsername(username);
    account->SetDomain(domain);
    account->SetPassword(password);
    account->SetAccessToken(accessToken);
    account->SetRefreshToken(refreshToken);
    account->SetTokenExpiry(tokenExpiry);
    account->SetDeviceId(deviceId);
    account->SetDeviceType(deviceType);

    if (!accessToken.empty() || !password.empty()) {
        // Direct/legacy path: the caller handed us the token (or password) inline.
        MojLogInfo(m_log,
                   "AccountCreated: seeding account (server=%s user=%s hasToken=%d) and starting sync",
                   server.c_str(), username.c_str(), (int)!accessToken.empty());
        client->SeedAccount(account);
    } else {
        // Standard accounts-framework onCreate hands us only {accountId, config};
        // the bearer token lives in the Accounts keystore. Fetch it, then seed.
        MojLogInfo(m_log,
                   "AccountCreated: no inline token; fetching from Accounts keystore (server=%s user=%s)",
                   server.c_str(), username.c_str());
        client->SeedAccountWithCredentials(account);
    }

    // Reply success
    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::CreateBridgeAccount(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "CreateBridgeAccount called");

    std::string username, server, accessToken;
    (void)(GetStr(payload, "username", username) || GetStr(payload, "user", username));
    (void)(GetStr(payload, "server", server) || GetStr(payload, "serverUrl", server));
    (void)(GetStr(payload, "accessToken", accessToken));
    if (username.empty() || accessToken.empty()) {
        msg->replyError(MojErrInvalidArg, "username and accessToken are required");
        return MojErrNone;
    }
    if (server.empty()) {
        server = "https://outlook.office365.com";
    }

    if (m_pendingCreateMsg.get()) {
        msg->replyError(MojErrInternal, "Another account creation is in progress");
        return MojErrNone;
    }

    // Build the Accounts-service createAccount request. mojomail-eas is in the
    // template's writePermissions, so this call is accepted where a direct caller
    // (luna-send / the token bridge) would be refused. The bearer token is handed
    // over as the "common" credentials set; the Accounts service seals it in its
    // keystore and hands us back only {accountId, config} on onCreate, at which
    // point AccountCreated fetches it again via readCredentials.
    MojObject caPayload;
    caPayload.putString("templateId", _T("com.palm.eas"));
    caPayload.putString("username", username.c_str());

    MojObject provider;
    provider.putString("id", _T("com.palm.eas.mail"));
    MojObject providers;
    providers.push(provider);
    caPayload.put("capabilityProviders", providers);

    MojObject config;
    config.putString("server", server.c_str());
    config.putString("username", username.c_str());
    caPayload.put("config", config);

    MojObject common;
    common.putString("accessToken", accessToken.c_str());
    MojObject credentials;
    credentials.put("common", common);
    caPayload.put("credentials", credentials);

    m_pendingCreateMsg.reset(msg);
    m_pendingServer = server;
    m_pendingUsername = username;
    m_pendingToken = accessToken;
    try {
        MojRefCountedPtr<MojServiceRequest> req;
        MojErr err = m_service.createRequest(req);
        MojErrCheck(err);
        err = req->send(m_createAccountSlot, "com.palm.service.accounts", "createAccount", caPayload, 1);
        MojErrCheck(err);
    } catch (...) {
        m_pendingCreateMsg.reset();
        msg->replyError(MojErrInternal, "Failed to issue createAccount");
    }
    return MojErrNone;
}

MojErr EasBusDispatcher::CreateAccountResponse(MojObject& response, MojErr errCode)
{
    MojLogTrace(m_log);

    MojRefCountedPtr<MojServiceMessage> msg = m_pendingCreateMsg;
    m_pendingCreateMsg.reset();
    if (!msg.get()) {
        return MojErrNone;
    }

    if (errCode != MojErrNone) {
        // Surface the Accounts-service error text (e.g. DUPLICATE_ACCOUNT) to the caller.
        MojString errText;
        response.stringValue(errText);
        MojLogError(m_log, "createAccount failed: %d (%s)", (int)errCode, errText.data());
        msg->replyError(errCode, errText.data());
        return MojErrNone;
    }

    MojObject accountObj, accountId;
    if (response.get("result", accountObj)) {
        accountObj.get("_id", accountId);
    }
    MojString idStr;
    accountId.stringValue(idStr);
    MojLogInfo(m_log, "CreateBridgeAccount: account created, _id=%s", idStr.data());

    // Start the first sync directly from here with the bridge-supplied token.
    // The Accounts service also fires its onCreate (accountCreated) callback, but
    // that is blocked for com.palm.eas by LS2 ACGs (the accounts service is not
    // yet granted mojomail-eas.operation until a hub restart), so we cannot depend
    // on it. We already hold the token, so seed the state machine ourselves; this
    // instance then stays alive through the async OPTIONS/Provision/FolderSync.
    if (!accountId.undefined() && !m_pendingToken.empty()) {
        std::string server = m_pendingServer.empty() ? "https://outlook.office365.com"
                                                      : m_pendingServer;
        std::string deviceId = "LUNEOS";
        for (const char* p = idStr.data(); p && *p; ++p) {
            if (isalnum((unsigned char)*p)) deviceId += (char)toupper((unsigned char)*p);
        }
        if (deviceId.size() > 32) deviceId.resize(32);   // EAS DeviceId <= 32 chars

        boost::shared_ptr<EasAccount> account(new EasAccount());
        account->SetAccountId(accountId);
        account->SetServerUrl(server);
        account->SetUsername(m_pendingUsername);
        account->SetAccessToken(m_pendingToken);
        account->SetDeviceId(deviceId);
        account->SetDeviceType("LuneOS");

        MojLogInfo(m_log, "CreateBridgeAccount: seeding sync directly (server=%s user=%s)",
                   server.c_str(), m_pendingUsername.c_str());
        GetOrCreateClient(accountId)->SeedAccount(account);
    }
    m_pendingServer.clear();
    m_pendingUsername.clear();
    m_pendingToken.clear();

    MojObject reply;
    reply.putBool("returnValue", true);
    reply.put("accountId", accountId);
    msg->reply(reply);
    return MojErrNone;
}

MojErr EasBusDispatcher::AccountDeleted(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "AccountDeleted called");

    MojObject accountId;
    if (!payload.get("accountId", accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    // Stop any push and delete this account's db8 data (mail, folders, account
    // record). mojomail-eas owns those kinds, so this teardown must happen here —
    // the Accounts service's own del is permission-denied. The client is left in
    // m_clients until the async deletes finish (its slots own the requests); it
    // holds no live data afterwards and is reaped on the next service restart, so
    // it is not removed synchronously here (that would free the slots mid-delete).
    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);
    client->StopPing();
    client->PurgeAccountData();

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::AccountUpdated(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "AccountUpdated called");

    MojObject accountId;
    if (!payload.get("accountId", accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);

    // A refreshed OAuth bearer token arrives here: the token-bridge daemon calls
    // accountUpdated each time it mints a new one (and once on its startup, which
    // is what restarts sync after a reboot). Accept the same credential shapes as
    // AccountCreated — inline accessToken, config.accessToken, or
    // credentials.common.{accessToken,expiry}. Everything else about the account
    // (server, deviceId, provisioning) is already in the database, so SeedAccount()
    // loads it and overlays just the token, updating the single record in place and
    // resuming sync/DirectPush — no duplicate row, no re-provision.
    MojObject config, creds, credsCommon;
    (void)payload.get("config", config);
    (void)payload.get("credentials", creds);
    bool haveCommon = creds.get("common", credsCommon);

    std::string accessToken, refreshToken;
    (void)(GetStr(payload, "accessToken", accessToken) ||
           GetStr(config,  "accessToken", accessToken) ||
           GetStr(credsCommon, "accessToken", accessToken));
    (void)(GetStr(payload, "refreshToken", refreshToken) ||
           GetStr(config,  "refreshToken", refreshToken) ||
           GetStr(credsCommon, "refreshToken", refreshToken));
    MojInt64 tokenExpiry = 0;
    if (haveCommon) { credsCommon.get("expiry", tokenExpiry); }

    boost::shared_ptr<EasAccount> account(new EasAccount());
    account->SetAccountId(accountId);
    account->SetAccessToken(accessToken);
    account->SetRefreshToken(refreshToken);
    account->SetTokenExpiry(tokenExpiry);

    if (!accessToken.empty()) {
        MojLogInfo(m_log, "AccountUpdated: applying refreshed inline token and resuming sync");
        client->SeedAccount(account);
    } else {
        // No inline token: it lives in the Accounts keystore. Fetch + apply it.
        MojLogInfo(m_log, "AccountUpdated: no inline token; fetching from Accounts keystore");
        client->SeedAccountWithCredentials(account);
    }

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::AccountEnabled(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "AccountEnabled called");

    MojObject accountId;
    if (!payload.get("accountId", accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    bool enabled = true;
    payload.get("enabled", enabled);

    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);
    // TODO: Enable/disable client

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::SyncAccount(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "SyncAccount called");

    MojObject accountId;
    if (!payload.get("accountId", accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);
    client->SyncAccount();

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::SyncFolder(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "SyncFolder called");

    MojObject accountId, folderId;
    if (!payload.get("accountId", accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    if (!payload.get("folderId", folderId)) {
        msg->replyError(MojErrInvalidArg, "Missing folderId");
        return MojErrNone;
    }

    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);
    client->SyncFolder(folderId);

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::ValidateAccount(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "ValidateAccount called");
    EasDbg("ValidateAccount ENTER");

    // Log the full incoming payload so we can see the wizard's exact schema.
    MojString json;
    if (payload.toJson(json) == MojErrNone) {
        MojLogInfo(m_log, "ValidateAccount payload: %s", json.data());
        EasDbg("ValidateAccount payload: %s", json.data());
    }

    // Credentials/config can arrive at the top level or nested under config/credentials
    // depending on the wizard path — extract defensively from all of them.
    MojObject config, creds;
    EasDbg("cp: before config get");
    bool haveConfig = payload.get("config", config);
    EasDbg("cp: after config get (found=%d)", (int)haveConfig);
    bool haveCreds = payload.get("credentials", creds);
    EasDbg("cp: after creds get (found=%d)", (int)haveCreds);

    std::string server, username, domain, password, email;
    EasDbg("cp: before GetStr block");
    (void)(GetStr(payload, "serverUrl", server) || GetStr(payload, "server", server) ||
           GetStr(payload, "url", server)       || GetStr(payload, "hostname", server) ||
           GetStr(config,  "serverUrl", server) || GetStr(config,  "server", server) ||
           GetStr(config,  "url", server)       || GetStr(config,  "hostname", server));
    (void)(GetStr(payload, "username", username) || GetStr(payload, "user", username) ||
           GetStr(config,  "username", username) || GetStr(creds,   "username", username));
    (void)(GetStr(payload, "domain", domain) || GetStr(config, "domain", domain));
    (void)(GetStr(payload, "password", password) || GetStr(creds, "password", password) ||
           GetStr(config,  "password", password) || GetStr(creds, "common",   password));
    (void)(GetStr(payload, "email", email) || GetStr(config, "email", email) ||
           GetStr(payload, "emailAddress", email) || GetStr(config, "emailAddress", email));

    if (username.empty()) { username = email; }

    // OAuth2 (modern auth): the cloud-auth customUI's exchangeCode result reaches us
    // here as credentials.common.{accessToken,refreshToken,expiry} (same shape every
    // _cloudcore connector uses) once the Accounts framework round-trips it back
    // through validateAccount/accountCreated. Basic auth (password, above) and modern
    // auth are mutually exclusive in practice, but both get extracted defensively —
    // EasAccount::ApplyCurlAuth() picks Bearer over Basic whenever a token is present.
    MojObject credsCommon;
    bool haveCredsCommon = creds.get("common", credsCommon);
    std::string accessToken, refreshToken;
    MojInt64 tokenExpiry = 0;
    (void)(GetStr(payload, "accessToken", accessToken) || GetStr(config, "accessToken", accessToken) ||
           GetStr(credsCommon, "accessToken", accessToken));
    (void)(GetStr(payload, "refreshToken", refreshToken) || GetStr(config, "refreshToken", refreshToken) ||
           GetStr(credsCommon, "refreshToken", refreshToken));
    if (haveCredsCommon) { credsCommon.get("expiry", tokenExpiry); }

    EasAccount account;
    account.SetServerUrl(server);
    account.SetUsername(username);
    account.SetDomain(domain);
    account.SetPassword(password);
    account.SetAccessToken(accessToken);
    account.SetRefreshToken(refreshToken);
    account.SetTokenExpiry(tokenExpiry);

    // O365 modern auth (EAS.AccessAsUser.All) always talks to outlook.office365.com —
    // the OAuth flow never asked for a server, so default it when the wizard didn't
    // ask for one either (avoids the "no server URL" bail-out below for OAuth accounts).
    if (server.empty() && !accessToken.empty()) {
        server = "https://outlook.office365.com";
        account.SetServerUrl(server);
    }

    MojObject reply;

    if (server.empty()) {
        // Autodiscover not yet wired (Phase C) — for now a manual server is required.
        MojLogError(m_log, "ValidateAccount: no server URL in payload");
        reply.putBool("returnValue", false);
        reply.putInt("errorCode", MailError::INTERNAL_ERROR);
        reply.putString("errorText", "No Exchange server configured (autodiscover not yet implemented)");
        msg->reply(reply);
        return MojErrNone;
    }

    EasDbg("parsed server=%s user=%s domain=%s hasPassword=%d",
           server.c_str(), username.c_str(), domain.c_str(), (int)!password.empty());

    std::string serverUsed, errMsg;
    long httpCode = EasValidateProbe(account, serverUsed, errMsg);
    EasDbg("probe serverUsed=%s -> HTTP %ld err=%s", serverUsed.c_str(), httpCode, errMsg.c_str());
    EasDbg("cp: before MojLogInfo");
    MojLogInfo(m_log,
               "ValidateAccount probe: server=%s user=%s hasPassword=%d hasToken=%d -> HTTP %ld %s",
               serverUsed.c_str(), username.c_str(), (int)!password.empty(),
               (int)!account.GetAccessToken().empty(), httpCode, errMsg.c_str());
    EasDbg("cp: after MojLogInfo");

    if (httpCode == 200) {
        MojLogInfo(m_log, "ValidateAccount: SUCCESS");
        reply.putBool("returnValue", true);
    } else if (httpCode == 401 || httpCode == 403) {
        EasDbg("cp: before putBool");
        reply.putBool("returnValue", false);
        EasDbg("cp: before putInt");
        reply.putInt("errorCode", MailError::BAD_USERNAME_OR_PASSWORD);
        EasDbg("cp: before putString");
        reply.putString("errorText",
            "Authentication rejected by the server (HTTP 401). Office 365 requires OAuth2 modern auth.");
        EasDbg("cp: after putString");
    } else if (httpCode == 0) {
        reply.putBool("returnValue", false);
        reply.putInt("errorCode", MailError::CONNECTION_FAILED);
        reply.putString("errorText", errMsg.empty() ? "Connection failed" : errMsg.c_str());
    } else {
        char buf[96];
        snprintf(buf, sizeof(buf), "Unexpected server response: HTTP %ld", httpCode);
        reply.putBool("returnValue", false);
        reply.putInt("errorCode", MailError::INTERNAL_ERROR);
        reply.putString("errorText", buf);
    }
    EasDbg("cp: before msg->reply");
    msg->reply(reply);
    EasDbg("cp: after msg->reply");
    return MojErrNone;
}

MojErr EasBusDispatcher::AutoDiscover(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "AutoDiscover called");

    // TODO: Implement EAS autodiscover
    // Uses email address to find Exchange server URL

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

// Step 1 of the generic cloud-auth flow (com.palm.app.cloud-auth): build the
// Microsoft identity platform /authorize URL (PKCE S256) and hand back the
// code_verifier so exchangeCode can redeem it later. See EasOAuth.h for the
// endpoints/scope and the required Entra ID app registration.
MojErr EasBusDispatcher::GetAuthorizeUrl(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "GetAuthorizeUrl called");

    std::string codeVerifier;
    std::string url = EasOAuth::BuildAuthorizeUrl(codeVerifier);

    MojObject reply;
    if (codeVerifier.empty()) {
        reply.putBool("returnValue", false);
        reply.putString("errorCode", "PKCE_GENERATION_FAILED");
        msg->reply(reply);
        return MojErrNone;
    }

    reply.putBool("returnValue", true);
    reply.putString("url", url.c_str());
    reply.putString("codeVerifier", codeVerifier.c_str());
    msg->reply(reply);
    return MojErrNone;
}

// Step 3 of the generic cloud-auth flow: redeem the authorization code the embedded
// WebView captured (cloud-auth's checkOAuthRedirect) for tokens, and return them in
// the generic credentials.common shape every _cloudcore connector uses. The Accounts
// framework carries this through to accountCreated/validateAccount (see the
// credentials.common.{accessToken,refreshToken,expiry} extraction in ValidateAccount).
MojErr EasBusDispatcher::ExchangeCode(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "ExchangeCode called");

    std::string code, codeVerifier;
    (void)GetStr(payload, "code", code);
    (void)GetStr(payload, "codeVerifier", codeVerifier);

    MojObject reply;
    if (code.empty()) {
        reply.putBool("returnValue", false);
        reply.putString("errorCode", "NO_CODE");
        msg->reply(reply);
        return MojErrNone;
    }

    EasOAuthTokenResult tok = EasOAuth::ExchangeAuthorizationCode(code, codeVerifier);
    if (!tok.ok) {
        MojLogError(m_log, "ExchangeCode failed: %s / %s", tok.error.c_str(), tok.errorDescription.c_str());
        reply.putBool("returnValue", false);
        reply.putString("errorCode", tok.error.empty() ? "EXCHANGE_FAILED" : tok.error.c_str());
        reply.putString("errorText", tok.errorDescription.empty() ? "Token exchange failed" : tok.errorDescription.c_str());
        msg->reply(reply);
        return MojErrNone;
    }

    std::string email = EasOAuth::ExtractEmailFromIdToken(tok.idToken);

    MojObject common;
    common.putString("accessToken", tok.accessToken.c_str());
    if (!tok.refreshToken.empty()) {
        common.putString("refreshToken", tok.refreshToken.c_str());
    }
    common.putInt("expiry", tok.expiresIn);

    MojObject credentials;
    credentials.put("common", common);

    reply.putBool("returnValue", true);
    if (!email.empty()) {
        reply.putString("username", email.c_str());
        reply.putString("alias", email.c_str());
    }
    reply.put("credentials", credentials);
    msg->reply(reply);
    return MojErrNone;
}

MojErr EasBusDispatcher::DownloadAttachment(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "DownloadAttachment called");

    MojObject accountId;
    if (!payload.get("accountId", accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    // TODO: Queue download attachment command

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::MoveEmail(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "MoveEmail called");

    // TODO: Implement MoveItems command

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::DeleteEmail(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "DeleteEmail called");

    // TODO: Implement delete via Sync command

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::SendMail(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "SendMail called");

    // TODO: Implement SendMail command

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::MeetingResponse(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "MeetingResponse called");

    // TODO: Implement MeetingResponse command

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::SearchGal(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "SearchGal called");

    // TODO: Implement Search command for GAL

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::Ping(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "Ping called");

    // Simple ping response for health check
    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::Status(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "Status called");
    EasDbg("Status ENTER");

    MojObject reply;
    reply.putBool("returnValue", true);
    reply.putInt("clientCount", m_clients.size());

    // Add status for each client
    MojObject clients;
    typedef std::map<MojObject, MojRefCountedPtr<EasClient> >::const_iterator ClientIter;
    for (ClientIter it = m_clients.begin(); it != m_clients.end(); ++it) {
        MojObject clientStatus;
        MojString idStr;
        it->first.stringValue(idStr);
        clientStatus.putString("accountId", idStr.data());
        clientStatus.putInt("state", static_cast<int>(it->second->GetState()));
        clients.push(clientStatus);
    }
    reply.put("clients", clients);

    msg->reply(reply);

    return MojErrNone;
}

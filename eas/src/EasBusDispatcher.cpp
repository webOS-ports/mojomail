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
#include "commands/EasCommand.h"
#include "commands/GalSearchCommand.h"
#include "commands/FetchCommand.h"
#include "data/EasAccount.h"
#include "commands/SendMailCommand.h"
#include "commands/DeleteEmailCommand.h"
#include "commands/MoveEmailCommand.h"
#include "commands/MeetingResponseCommand.h"
#include "CommonErrors.h"
#include "core/MojServiceRequest.h"
#include <vector>
#include <curl/curl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <strings.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <string>

MojLogger EasBusDispatcher::s_log("com.palm.eas.dispatcher");

namespace {

// Pull a non-empty string field out of a MojObject (returns false if absent/empty).
// Only a string counts: MojObject::get(key, MojString&) turns any other type
// into its text, and a null accessToken would be sent as the token "null".
bool GetStr(const MojObject& obj, const MojChar* key, std::string& out)
{
    MojObject value;
    if (!obj.get(key, value) || value.type() != MojObject::TypeString) {
        return false;
    }
    MojString s;
    if (value.stringValue(s) == MojErrNone && s.length() > 0) {
        out = s.data();
        return true;
    }
    return false;
}

// The account a call is for. Account ids are strings; anything else (null, a
// number, an object) is a missing id and must not make a client.
bool GetAccountId(const MojObject& payload, MojObject& accountId)
{
    MojObject value;
    if (!payload.get("accountId", value) || value.type() != MojObject::TypeString) {
        return false;
    }
    MojString s;
    if (value.stringValue(s) != MojErrNone || s.empty()) {
        return false;
    }
    accountId = value;
    return true;
}

// Collect message ids from a payload into a vector<MojObject>. Accepts an array
// under arrayKey (e.g. "emailIds") and/or a single value under singleKey ("emailId").
void CollectIds(const MojObject& payload, const MojChar* arrayKey, const MojChar* singleKey,
                std::vector<MojObject>& out)
{
    MojObject arr;
    if (payload.get(arrayKey, arr) && arr.type() == MojObject::TypeArray) {
        for (MojObject::ConstArrayIterator it = arr.arrayBegin(); it != arr.arrayEnd(); ++it) {
            out.push_back(*it);
        }
    }
    MojObject single;
    if (payload.get(singleKey, single) && !single.undefined()) {
        out.push_back(single);
    }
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
    { "accountPreferencesChanged", (Callback)&EasBusDispatcher::AccountPreferencesChanged },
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
    , m_reapSource(0)
    , m_log(s_log)
    , m_createAccountSlot(this, &EasBusDispatcher::CreateAccountResponse)
{
    MojLogTrace(m_log);
}

EasBusDispatcher::~EasBusDispatcher()
{
    MojLogTrace(m_log);
    // Normally close() has done this already.
    ReleaseClients();
}

MojErr EasBusDispatcher::open()
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "Opening EAS bus dispatcher");

    // Add methods to the service
    MojErr err = addMethods(s_methods);
    MojErrCheck(err);

    return MojErrNone;
}

MojErr EasBusDispatcher::close()
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "Closing EAS bus dispatcher");

    // Stop the clients first: that ends the transfers that are out (a Ping is
    // held by the server for minutes, and the pool below waits for its
    // threads) and anything a client would start when one comes back.
    typedef std::map<MojObject, MojRefCountedPtr<EasClient> >::iterator ClientIter;
    for (ClientIter it = m_clients.begin(); it != m_clients.end(); ++it) {
        it->second->Shutdown();
    }

    // Drain the HTTP worker pool before the clients (and their commands) are
    // destroyed, so that no worker is inside curl_easy_perform() when they go.
    // A completion a worker has posted still holds its command and its client
    // (see Transfer in EasCommand.cpp), wherever the main loop gets to.
    EasNetworkCommand::ShutdownHttpTransfers();

    // Clean up all clients
    ReleaseClients();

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
    MojRefCountedPtr<EasClient> client = CreateClient(accountId);

    m_clients[accountId] = client;
    return client;
}

MojRefCountedPtr<EasClient> EasBusDispatcher::CreateClient(const MojObject& accountId)
{
    return MojRefCountedPtr<EasClient>(
        new EasClient(&m_service, this, accountId, m_dbInterface));
}

void EasBusDispatcher::RemoveClient(const MojObject& accountId)
{
    MojLogTrace(m_log);

    std::map<MojObject, MojRefCountedPtr<EasClient> >::iterator it = m_clients.find(accountId);
    if (it == m_clients.end()) {
        return;
    }
    MojRefCountedPtr<EasClient> client = it->second;
    m_clients.erase(it);

    client->Shutdown();
    if (client->HasActiveCommands()) {
        // They refer to the client and have yet to come back. Erasing it from
        // the map was all this function did, which freed the client under them.
        m_retiredClients.push_back(client);
    }
    // Otherwise it goes when this reference does - or, with a purge of its
    // account under way, when the last answer to that is in: a request holds
    // the handler of the slot it is connected to.
}

void EasBusDispatcher::ReleaseClients()
{
    typedef std::map<MojObject, MojRefCountedPtr<EasClient> >::iterator ClientIter;
    for (ClientIter it = m_clients.begin(); it != m_clients.end(); ++it) {
        it->second->Shutdown();
        it->second->DetachDispatcher();
    }
    for (size_t i = 0; i < m_retiredClients.size(); ++i) {
        m_retiredClients[i]->DetachDispatcher();
    }
    m_clients.clear();
    m_retiredClients.clear();
    if (m_reapSource != 0) {
        g_source_remove(m_reapSource);
        m_reapSource = 0;
    }
}

void EasBusDispatcher::ClientDrained(EasClient* client)
{
    // Called by the client from under its last command: not released here.
    (void)client;
    if (!m_retiredClients.empty() && m_reapSource == 0) {
        m_reapSource = g_idle_add(&EasBusDispatcher::ReapCallback, this);
    }
}

gboolean EasBusDispatcher::ReapCallback(gpointer data)
{
    EasBusDispatcher* self = static_cast<EasBusDispatcher*>(data);
    self->m_reapSource = 0;
    self->ReapRetiredClients();
    return FALSE;
}

void EasBusDispatcher::ReapRetiredClients()
{
    std::vector<MojRefCountedPtr<EasClient> > still;
    for (size_t i = 0; i < m_retiredClients.size(); ++i) {
        if (m_retiredClients[i]->HasActiveCommands()) {
            still.push_back(m_retiredClients[i]);
        }
    }
    m_retiredClients.swap(still);
    // `still` now holds the clients that are done, and lets go of them here.
}

MojErr EasBusDispatcher::AccountCreated(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "AccountCreated called");

    MojObject accountId;
    if (!GetAccountId(payload, accountId)) {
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
    MojRefCountedPtr<MojServiceRequest> req;
    MojErr err = m_service.createRequest(req);
    if (err == MojErrNone) {
        err = req->send(m_createAccountSlot, "com.palm.service.accounts", "createAccount", caPayload, 1);
    }
    if (err != MojErrNone) {
        // Not sent: there will be no answer to wait for. (Left pending, every
        // later createBridgeAccount was refused as "in progress".)
        MojLogError(m_log, "CreateBridgeAccount: createAccount could not be sent (%d)", (int)err);
        m_createAccountSlot.cancel();
        m_pendingCreateMsg.reset();
        m_pendingServer.clear();
        m_pendingUsername.clear();
        m_pendingToken.clear();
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
    std::string idText;
    if (!GetStr(accountObj, "_id", idText)) {
        // No account id in the answer: there is no account to sync and none to
        // tell the caller about. This used to be answered returnValue true with
        // an accountId that was not there, so the caller took the account for
        // made.
        MojLogError(m_log, "CreateBridgeAccount: the Accounts service answered without an account id");
        m_pendingServer.clear();
        m_pendingUsername.clear();
        m_pendingToken.clear();
        msg->replyError(MojErrInternal, "createAccount returned no account id");
        return MojErrNone;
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
    if (!GetAccountId(payload, accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    // Delete this account's db8 data (mail, folders, account record).
    // mojomail-eas owns those kinds, so this teardown must happen here — the
    // Accounts service's own del is permission-denied. Then take the client out
    // of service: push stops, what it has queued is failed, what it has on the
    // wire is cancelled, and it is let go when its commands have come back and
    // the deletes are answered (the requests hold it until then). It used to
    // stay in m_clients, idle and ready to sync the deleted account for the
    // next syncAccount, until the service restarted.
    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);
    client->PurgeAccountData();
    RemoveClient(accountId);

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
    if (!GetAccountId(payload, accountId)) {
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
    if (!GetAccountId(payload, accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    // The Accounts service calls this for the account as a whole: the payload
    // names no capability (the template points MAIL, CALENDAR and CONTACTS at
    // this one method), so there is nothing here to tell them apart by.
    // Disabled: no push and no sync, and what is running is stopped, until it
    // is enabled again; a client that is made for this is made disabled, so
    // that a syncAccount that follows starts nothing either. Enabled: a client
    // that was disabled syncs and, in push mode, pushes again; so does one
    // that was doing nothing, and one that is at work is left to it (see
    // EasClient::Enable()). The state is this process's: it is not stored.
    // Without a true or false there is nothing to do; the call is answered as
    // it always was.
    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);
    MojObject enabled;
    if (payload.get("enabled", enabled) && enabled.type() == MojObject::TypeBool) {
        if (enabled.boolValue()) {
            client->Enable();
        } else {
            client->Disable();
        }
    }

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
    if (!GetAccountId(payload, accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);
    client->SyncAccount();

    // Called by the scheduled sync activity (EasClient::UpdateSyncSchedule()):
    // the activity manager adds what it is to the payload, and waits for the
    // activity to be completed before it schedules the next one.
    // The id is a number; MojObject's own getter would make one of a string.
    MojObject activity;
    MojObject activityId;
    if (payload.get("$activity", activity) && activity.type() == MojObject::TypeObject &&
        activity.get("activityId", activityId) && activityId.type() == MojObject::TypeInt) {
        client->ScheduledSyncStarted(activityId.intValue());
    }

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::AccountPreferencesChanged(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "AccountPreferencesChanged called");

    MojObject accountId;
    if (!GetAccountId(payload, accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    // The callback of the watch on the account record's settings
    // (EasClient::UpdatePreferencesWatch()): the email app's Account Settings
    // wrote a sync frequency or a sync window.
    GetOrCreateClient(accountId)->PreferencesChanged();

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
    if (!GetAccountId(payload, accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    if (!payload.get("folderId", folderId)) {
        msg->replyError(MojErrInvalidArg, "Missing folderId");
        return MojErrNone;
    }

    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);
    bool reset = false;
    payload.get("reset", reset);
    client->SyncFolder(folderId, reset);

    MojObject reply;
    reply.putBool("returnValue", true);
    msg->reply(reply);

    return MojErrNone;
}

MojErr EasBusDispatcher::ValidateAccount(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "ValidateAccount called");

    // Credentials/config can arrive at the top level or nested under config/credentials
    // depending on the wizard path — extract defensively from all of them.
    MojObject config, creds;
    (void)payload.get("config", config);
    (void)payload.get("credentials", creds);

    std::string server, username, domain, password, email;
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


    std::string serverUsed, errMsg;
    long httpCode = EasValidateProbe(account, serverUsed, errMsg);
    MojLogInfo(m_log,
               "ValidateAccount probe: server=%s user=%s hasPassword=%d hasToken=%d -> HTTP %ld %s",
               serverUsed.c_str(), username.c_str(), (int)!password.empty(),
               (int)!account.GetAccessToken().empty(), httpCode, errMsg.c_str());

    if (httpCode == 200) {
        MojLogInfo(m_log, "ValidateAccount: SUCCESS");
        reply.putBool("returnValue", true);
    } else if (httpCode == 401 || httpCode == 403) {
        reply.putBool("returnValue", false);
        reply.putInt("errorCode", MailError::BAD_USERNAME_OR_PASSWORD);
        reply.putString("errorText",
            "Authentication rejected by the server (HTTP 401). Office 365 requires OAuth2 modern auth.");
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
    msg->reply(reply);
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

namespace {

// On-disk root for EAS bodies/attachments — mirrors SyncCommand's kBodyRoot.
// Everything on LuneOS runs as root, so a plain file here is readable by the
// Email app's webview.
const char* const kAttBodyRoot = "/var/lib/mojomail-eas/bodies";

void AttMakeDirs(const std::string& path)
{
    std::string partial;
    for (size_t i = 0; i < path.length(); ++i) {
        partial += path[i];
        if (path[i] == '/' && partial.length() > 1) {
            mkdir(partial.c_str(), 0755);  // ignore EEXIST
        }
    }
    mkdir(path.c_str(), 0755);
}

std::string AttSanitize(const std::string& in)
{
    std::string out;
    out.reserve(in.length());
    for (size_t i = 0; i < in.length(); ++i) {
        char c = in[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
            out += c;
        } else {
            out += '_';
        }
    }
    if (out.empty()) {
        out = "att";
    }
    return out;
}

// Pick a file extension from a MIME type. Strips any ";charset=..." parameter and
// maps a few common types; otherwise uses the sanitized subtype, falling back to
// "bin".
std::string AttExtFromMime(const std::string& mimeIn)
{
    std::string mime = mimeIn;
    size_t semi = mime.find(';');
    if (semi != std::string::npos) {
        mime = mime.substr(0, semi);
    }
    // trim
    size_t a = mime.find_first_not_of(" \t");
    size_t b = mime.find_last_not_of(" \t");
    if (a == std::string::npos) {
        return "bin";
    }
    mime = mime.substr(a, b - a + 1);

    if (mime == "image/jpeg" || mime == "image/jpg") return "jpg";
    if (mime == "image/png")  return "png";
    if (mime == "image/gif")  return "gif";
    if (mime == "image/bmp")  return "bmp";
    if (mime == "application/pdf") return "pdf";
    if (mime == "text/plain") return "txt";
    if (mime == "text/html")  return "html";

    size_t slash = mime.find('/');
    if (slash != std::string::npos && slash + 1 < mime.length()) {
        return AttSanitize(mime.substr(slash + 1));
    }
    return "bin";
}

// The most an attachment may be: the largest message Exchange Online takes is
// 150 MB. A server that keeps sending is stopped here, before the disk is full.
const MojUInt64 kMaxAttachmentBytes = 150ULL * 1024 * 1024;

// Drives the asynchronous downloadAttachment flow for one request:
//   db get email -> find part by _id -> ItemOperations Fetch, a range at a
//   time (FetchCommand has why), each written to a temporary file as it comes
//   -> rename to the attachment's name -> db merge (persist part.path) ->
//   reply with the path.
// A caller that subscribed gets a reply after each range, with the bytes so
// far and the size the server gave.
// Refcounted (MojSignalHandler) and keeps itself alive via m_self across the
// async db round trips and transfers; m_self is cleared once the final reply
// has been sent.
class AttachmentDownloadOp : public MojSignalHandler
{
public:
    AttachmentDownloadOp(MojLunaService& service,
                         const MojRefCountedPtr<EasClient>& client,
                         MojServiceMessage* msg,
                         const MojObject& accountId,
                         const MojObject& emailId,
                         const std::string& partId,
                         bool subscribe,
                         const std::string& root,
                         MojLogger& log)
        : m_service(service)
        , m_client(client)
        , m_msg(msg)
        , m_accountId(accountId)
        , m_emailId(emailId)
        , m_partId(partId)
        , m_subscribe(subscribe)
        , m_root(root)
        , m_log(log)
        , m_file(NULL)
        , m_bytes(0)
        , m_getSlot(this, &AttachmentDownloadOp::GetEmailResponse)
        , m_mergeSlot(this, &AttachmentDownloadOp::MergeResponse)
        , m_fetchSlot(this, &AttachmentDownloadOp::FetchDone)
    {
    }

    MojErr Start()
    {
        m_self.reset(this);  // stay alive across the async steps

        MojObject ids;
        ids.push(m_emailId);
        MojObject payload;
        payload.put("ids", ids);

        MojRefCountedPtr<MojServiceRequest> req;
        MojErr err = m_service.createRequest(req);
        if (err != MojErrNone) {
            ReplyError(err, "Failed to create db request");
            return MojErrNone;
        }
        err = req->send(m_getSlot, "com.palm.db", "get", payload, 1);
        if (err != MojErrNone) {
            ReplyError(err, "Failed to issue db get");
        }
        return MojErrNone;
    }

private:
    MojErr GetEmailResponse(MojObject& response, MojErr errCode)
    {
        if (errCode != MojErrNone) {
            ReplyError(errCode, "Failed to load email");
            return MojErrNone;
        }

        MojObject results;
        MojObject email;
        if (!response.get("results", results) || !results.at(0, email)) {
            ReplyError(MojErrInternal, "Email not found");
            return MojErrNone;
        }
        m_email = email;

        // Find the part whose _id matches the requested partId; read its EAS
        // FileReference (stored in "section" by SyncCommand) and mimeType.
        MojObject parts;
        bool haveParts = email.get("parts", parts);  // 2-arg bool get
        std::string fileRef;
        bool matched = false;
        if (haveParts) {
            for (MojObject::ConstArrayIterator it = parts.arrayBegin();
                 it != parts.arrayEnd(); ++it) {
                std::string id = GetStr(*it, "_id");
                if (id == m_partId) {
                    fileRef = GetStr(*it, "section");
                    m_mimeType = GetStr(*it, "mimeType");
                    matched = true;
                    break;
                }
            }
        }

        if (!matched) {
            ReplyError(MojErrInternal, "Part not found in email");
            return MojErrNone;
        }
        if (fileRef.empty()) {
            ReplyError(MojErrInternal, "Part has no FileReference to download");
            return MojErrNone;
        }

        if (!m_client.get() || !m_client->GetAccount()) {
            // The client must be warm (account + protocol state loaded from an
            // earlier sync this session) to build an authenticated request.
            ReplyError(MojErrInternal, "Account not ready; sync the account first");
            return MojErrNone;
        }

        // The transfers run on a worker thread: FetchDone() has each range.
        m_fetch.reset(new FetchCommand(*m_client, fileRef));
        RequestRange();
        return MojErrNone;
    }

    // Ask for the bytes that follow the ones already written. Nothing may be
    // done after this returns: a request that cannot even be made fails from
    // within Run(), and that ends the operation.
    void RequestRange()
    {
        if (m_client->IsStopped()) {
            // The account was deleted or disabled meanwhile.
            Fail("Account is no longer in service");
            return;
        }
        // The command outlives its own Run(), whatever that leads to.
        MojRefCountedPtr<FetchCommand> fetch = m_fetch;
        fetch->NextRange(m_bytes);
        // Each time: a signal that fired has let go of its slots.
        fetch->Completed(m_fetchSlot);
        fetch->Run();
    }

    MojErr FetchDone(FetchCommand* fetch)
    {
        if (!fetch->Succeeded()) {
            Fail(fetch->GetErrorText().empty() ? std::string("Attachment fetch failed")
                                               : fetch->GetErrorText());
            return MojErrNone;
        }

        // The data has to be the bytes that come next. A server that says
        // nothing about a range has sent the whole attachment, which can only
        // be the first answer.
        if (fetch->HasRange() ? fetch->GetRangeStart() != m_bytes : m_bytes != 0) {
            Fail("Fetch answered with another range than the one asked for");
            return MojErrNone;
        }

        const std::vector<unsigned char>& data = fetch->GetData();
        if ((fetch->HasTotal() && fetch->GetTotal() > kMaxAttachmentBytes)
            || data.size() > kMaxAttachmentBytes - m_bytes) {
            Fail("Attachment is too large");
            return MojErrNone;
        }

        if (!m_file && !OpenFile(fetch->GetContentType())) {
            Fail("Failed to open attachment file for writing");
            return MojErrNone;
        }
        if (fwrite(&data[0], 1, data.size(), m_file) != data.size()) {
            Fail("Failed to write attachment file");
            return MojErrNone;
        }
        m_bytes += data.size();

        // Is that all? The server's total says so; without one, a range that
        // came back shorter than asked for was the last.
        bool complete;
        if (!fetch->HasRange()) {
            complete = true;
        } else if (fetch->HasTotal()) {
            complete = m_bytes >= fetch->GetTotal();
        } else {
            complete = data.size() < fetch->GetLength();
        }

        // Interim progress (only for a subscribed caller).
        if (m_subscribe) {
            MojObject progress;
            progress.putBool("returnValue", true);
            progress.putInt("bytesDownloaded", static_cast<MojInt64>(m_bytes));
            progress.putInt("totalBytes", static_cast<MojInt64>(
                !complete && fetch->HasTotal() ? fetch->GetTotal() : m_bytes));
            m_msg->reply(progress);
        }

        if (!complete) {
            RequestRange();
            return MojErrNone;
        }

        // All of it is there: give the file its name.
        const bool closed = fclose(m_file) == 0;
        m_file = NULL;
        if (!closed || rename(m_tempPath.c_str(), m_path.c_str()) != 0) {
            Fail("Failed to write attachment file");
            return MojErrNone;
        }
        m_tempPath.clear();

        // Persist the downloaded path onto the matching part, then reply.
        MojObject parts;
        m_email.get("parts", parts);
        MojObject newParts;
        for (MojObject::ConstArrayIterator it = parts.arrayBegin();
             it != parts.arrayEnd(); ++it) {
            MojObject part = *it;
            if (GetStr(part, "_id") == m_partId) {
                part.putString("path", m_path.c_str());
            }
            newParts.push(part);
        }

        MojObject merged;
        merged.put("_id", m_emailId);
        merged.put("parts", newParts);

        MojObject objects;
        objects.push(merged);
        MojObject mergePayload;
        mergePayload.put("objects", objects);

        MojRefCountedPtr<MojServiceRequest> req;
        MojErr err = m_service.createRequest(req);
        if (err == MojErrNone) {
            err = req->send(m_mergeSlot, "com.palm.db", "merge", mergePayload, 1);
        }
        if (err != MojErrNone) {
            // The file is written; the path just didn't get persisted. Still hand
            // the caller the path so the current view works.
            MojLogWarning(m_log, "DownloadAttachment: db merge could not be issued (%d)", (int)err);
            ReplyFinal();
        }
        return MojErrNone;
    }

    // The file the ranges are written to, in the account's directory:
    //   /var/lib/mojomail-eas/bodies/<accountId>/att_<id>_<part>.<ext>
    // under a name of its own until it is complete, so that a download that
    // fails half way leaves nothing that looks like the attachment, and two
    // downloads of one attachment do not write to one file.
    bool OpenFile(const std::string& contentType)
    {
        if (!contentType.empty()) {
            m_mimeType = contentType;
        }

        MojString accIdStr;
        m_accountId.stringValue(accIdStr);
        std::string serverId = GetStr(m_email, "serverId");
        if (serverId.empty()) {
            MojString emailIdStr;
            m_emailId.stringValue(emailIdStr);
            serverId = std::string(emailIdStr.data(), emailIdStr.length());
        }

        std::string dir = m_root + "/" +
                          AttSanitize(std::string(accIdStr.data(), accIdStr.length()));
        AttMakeDirs(dir);

        const std::string stem = dir + "/att_" + AttSanitize(serverId) + "_" +
                                 AttSanitize(m_partId) + ".";
        m_path = stem + AttExtFromMime(m_mimeType);

        std::vector<char> temp(stem.begin(), stem.end());
        const char suffix[] = "part.XXXXXX";
        temp.insert(temp.end(), suffix, suffix + sizeof(suffix));  // with its NUL
        const int fd = mkstemp(&temp[0]);
        if (fd < 0) {
            return false;
        }
        m_tempPath = &temp[0];
        // mkstemp() makes it private; the attachment is read by the app that
        // shows it, as the file was before it had a temporary name.
        if (fchmod(fd, 0644) == 0) {
            m_file = fdopen(fd, "wb");
        }
        if (!m_file) {
            close(fd);
            DiscardFile();
            return false;
        }
        return true;
    }

    // Close and remove the file of a download that did not finish.
    void DiscardFile()
    {
        if (m_file) {
            fclose(m_file);
            m_file = NULL;
        }
        if (!m_tempPath.empty()) {
            unlink(m_tempPath.c_str());
            m_tempPath.clear();
        }
    }

    // The download failed: nothing of it stays, and the caller is told.
    void Fail(const std::string& text)
    {
        DiscardFile();
        ReplyError(MojErrInternal, text);
    }

    MojErr MergeResponse(MojObject& response, MojErr errCode)
    {
        (void)response;
        if (errCode != MojErrNone) {
            MojLogWarning(m_log, "DownloadAttachment: db merge failed (%d)", (int)errCode);
        }
        ReplyFinal();
        return MojErrNone;
    }

    void ReplyFinal()
    {
        MojObject reply;
        reply.putBool("returnValue", true);
        reply.putInt("bytesDownloaded", static_cast<MojInt64>(m_bytes));
        reply.putInt("totalBytes", static_cast<MojInt64>(m_bytes));
        reply.putString("path", m_path.c_str());
        m_msg->reply(reply);
        Done();
    }

    void ReplyError(MojErr err, const std::string& text)
    {
        MojLogError(m_log, "DownloadAttachment error: %s (%d)", text.c_str(), (int)err);
        MojObject reply;
        reply.putBool("returnValue", false);
        reply.putInt("errorCode", (int)err);
        reply.putString("errorText", text.c_str());
        m_msg->reply(reply);
        Done();
    }

    void Done()
    {
        // Clear the self-reference last; may delete `this`, so touch nothing after.
        m_self.reset();
    }

    static std::string GetStr(const MojObject& obj, const char* key)
    {
        MojString s;
        bool found = false;
        if (obj.get(key, s, found) == MojErrNone && found) {
            return std::string(s.data(), s.length());
        }
        return std::string();
    }

    MojLunaService&                 m_service;
    MojRefCountedPtr<EasClient>     m_client;
    MojRefCountedPtr<MojServiceMessage> m_msg;
    MojObject                       m_accountId;
    MojObject                       m_emailId;
    std::string                     m_partId;
    bool                            m_subscribe;
    std::string                     m_root;
    MojLogger&                      m_log;

    MojObject                       m_email;
    std::string                     m_mimeType;
    std::string                     m_path;      // the attachment, once complete
    std::string                     m_tempPath;  // the file while it is written
    FILE*                           m_file;
    MojUInt64                       m_bytes;     // written so far

    MojRefCountedPtr<FetchCommand>  m_fetch;
    MojRefCountedPtr<AttachmentDownloadOp> m_self;

    MojServiceRequest::ReplySignal::Slot<AttachmentDownloadOp> m_getSlot;
    MojServiceRequest::ReplySignal::Slot<AttachmentDownloadOp> m_mergeSlot;
    FetchCommand::CompletedSignal::Slot<AttachmentDownloadOp>  m_fetchSlot;
};

} // namespace

MojErr EasBusDispatcher::DownloadAttachment(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "DownloadAttachment called");

    MojObject accountId;
    if (!GetAccountId(payload, accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    MojObject emailId;
    if (!payload.get("emailId", emailId)) {
        msg->replyError(MojErrInvalidArg, "Missing emailId");
        return MojErrNone;
    }

    std::string partId;
    if (!GetStr(payload, "partId", partId)) {
        // The app maps partId to a part by its _id; it must be a string.
        MojObject partIdObj;
        if (payload.get("partId", partIdObj)) {
            MojString s;
            partIdObj.stringValue(s);
            partId = std::string(s.data(), s.length());
        }
    }
    if (partId.empty()) {
        msg->replyError(MojErrInvalidArg, "Missing partId");
        return MojErrNone;
    }

    bool subscribe = false;
    payload.get("subscribe", subscribe);  // 2-arg bool get returns found

    // Reuse the account's existing (warm) client so the Fetch carries its
    // server/token/protocol state; create one if absent (it will report
    // "account not ready" if it has no account loaded yet).
    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);

    MojRefCountedPtr<AttachmentDownloadOp> op(
        new AttachmentDownloadOp(m_service, client, msg, accountId, emailId,
                                 partId, subscribe, AttachmentRoot(), m_log));
    return op->Start();
}

std::string EasBusDispatcher::AttachmentRoot() const
{
    return kAttBodyRoot;
}

// moveEmail: {accountId, emailIds:[...] (or emailId), destFolderId (or folderId)}.
// The command resolves emailIds -> EAS serverIds (and their source collections)
// and destFolderId -> EAS collection id, issues MoveItems, and replies itself.
MojErr EasBusDispatcher::MoveEmail(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "MoveEmail called");

    MojObject accountId;
    if (!GetAccountId(payload, accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    MojObject destFolderId;
    if (!payload.get("destFolderId", destFolderId) && !payload.get("folderId", destFolderId)) {
        msg->replyError(MojErrInvalidArg, "Missing destFolderId");
        return MojErrNone;
    }

    std::vector<MojObject> emailIds;
    CollectIds(payload, "emailIds", "emailId", emailIds);
    if (emailIds.empty()) {
        msg->replyError(MojErrInvalidArg, "Missing emailIds");
        return MojErrNone;
    }

    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);
    MojRefCountedPtr<EasCommand> cmd(new MoveEmailCommand(*client, msg, emailIds, destFolderId));
    client->QueueCommand(cmd);
    // Reply is sent by the command once the server responds.
    return MojErrNone;
}

// deleteEmail: {accountId, folderId, emailIds:[...] (or emailId), permanent?}.
// Deletes via a Sync command; by default DeletesAsMoves=1 (to Deleted Items),
// or permanent (0) when "permanent":true.
MojErr EasBusDispatcher::DeleteEmail(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "DeleteEmail called");

    MojObject accountId;
    if (!GetAccountId(payload, accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    MojObject folderId;
    if (!payload.get("folderId", folderId)) {
        msg->replyError(MojErrInvalidArg, "Missing folderId");
        return MojErrNone;
    }

    std::vector<MojObject> emailIds;
    CollectIds(payload, "emailIds", "emailId", emailIds);
    if (emailIds.empty()) {
        msg->replyError(MojErrInvalidArg, "Missing emailIds");
        return MojErrNone;
    }

    bool permanent = false;
    payload.get("permanent", permanent);

    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);
    MojRefCountedPtr<EasCommand> cmd(
        new DeleteEmailCommand(*client, msg, folderId, emailIds, /*deletesAsMoves=*/!permanent));
    client->QueueCommand(cmd);
    return MojErrNone;
}

// sendMail: {accountId, emailId}. The command reads the composed/outbox email,
// builds the MIME, sends it (ComposeMail WBXML for 14.0+, raw MIME otherwise),
// deletes the local copy on success, and replies itself.
MojErr EasBusDispatcher::SendMail(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "SendMail called");

    MojObject accountId;
    if (!GetAccountId(payload, accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    // Two shapes are accepted: the Email app's compose path hands the whole
    // com.palm.email object inline as "email" (body in parts[].content); the
    // outbox/db path passes "emailId"/"id" to be loaded (and deleted) from db8.
    MojObject emailObj;
    bool haveInline = payload.get("email", emailObj) &&
                      emailObj.type() == MojObject::TypeObject;

    MojObject emailId;
    bool haveId = payload.get("emailId", emailId) || payload.get("id", emailId);

    if (!haveInline && !haveId) {
        msg->replyError(MojErrInvalidArg, "Missing emailId or email");
        return MojErrNone;
    }

    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);
    MojRefCountedPtr<EasCommand> cmd;
    if (haveInline) {
        cmd.reset(new SendMailCommand(*client, msg, emailObj, true));
    } else {
        cmd.reset(new SendMailCommand(*client, msg, emailId));
    }
    client->QueueCommand(cmd);
    return MojErrNone;
}

// meetingResponse: {accountId, emailId, response} where response is
// 1=accept, 2=tentative, 3=decline. (A calendarEventId-based path is not yet
// wired — calendar sync isn't implemented — so the meeting-request email id is
// the supported input.)
MojErr EasBusDispatcher::MeetingResponse(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "MeetingResponse called");

    MojObject accountId;
    if (!GetAccountId(payload, accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    MojObject emailId;
    if (!payload.get("emailId", emailId)) {
        msg->replyError(MojErrInvalidArg, "Missing emailId (calendarEventId not yet supported)");
        return MojErrNone;
    }

    MojInt64 response = 0;
    if (!payload.get("response", response)) {
        (void)payload.get("userResponse", response);
    }
    if (response < 1 || response > 3) {
        msg->replyError(MojErrInvalidArg, "response must be 1 (accept), 2 (tentative) or 3 (decline)");
        return MojErrNone;
    }

    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);
    MojRefCountedPtr<EasCommand> cmd(
        new MeetingResponseCommand(*client, msg, emailId, static_cast<int>(response)));
    client->QueueCommand(cmd);
    return MojErrNone;
}

MojErr EasBusDispatcher::SearchGal(MojServiceMessage* msg, MojObject& payload)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "SearchGal called");

    MojObject accountId;
    if (!GetAccountId(payload, accountId)) {
        msg->replyError(MojErrInvalidArg, "Missing accountId");
        return MojErrNone;
    }

    std::string query;
    if (!GetStr(payload, "query", query)) {
        msg->replyError(MojErrInvalidArg, "Missing or empty query");
        return MojErrNone;
    }

    // Optional result cap (EAS Search <Range> is 0-based; GalSearchCommand turns a
    // limit of N into "0-(N-1)"). Default to 100; clamp to a sane positive value.
    MojInt64 limit = 100;
    (void)payload.get("limit", limit);
    if (limit < 1)   { limit = 1; }
    if (limit > 1000) { limit = 1000; }

    // Same client-acquisition pattern as SyncAccount/SyncFolder: GetOrCreateClient
    // hands back the per-account EasClient (its account/token/protocol version are
    // loaded from db8 — synchronously if the client is already warm, otherwise the
    // command sits in the client's queue until the account load completes and the
    // state machine runs it). The command carries the bus message and replies to it
    // itself once the Search round trip finishes, so this handler does NOT reply.
    MojRefCountedPtr<EasClient> client = GetOrCreateClient(accountId);
    MojRefCountedPtr<GalSearchCommand> cmd(
        new GalSearchCommand(*client, msg, query, static_cast<int>(limit)));
    client->QueueCommand(cmd);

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

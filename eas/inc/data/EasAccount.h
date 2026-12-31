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

#ifndef EASACCOUNT_H_
#define EASACCOUNT_H_

#include "core/MojObject.h"
#include <curl/curl.h>
#include <string>

/**
 * EasAccount - Exchange ActiveSync account data
 *
 * Stores account configuration including server URL, credentials,
 * sync settings, and protocol state.
 */
class EasAccount
{
public:
    EasAccount();
    virtual ~EasAccount();

    // Serialization
    MojErr FromDatabase(const MojObject& obj);
    MojErr ToDatabase(MojObject& obj) const;

    // Account identifiers
    const MojObject& GetId() const { return m_id; }
    void SetId(const MojObject& id) { m_id = id; }

    // db8 revision. A put that carries _id must also carry the current _rev or db8
    // rejects it with MojErrDbRevNotSpecified (-3960); every save captures the rev
    // the put response returns so the next update is accepted.
    const MojObject& GetRev() const { return m_rev; }
    void SetRev(const MojObject& rev) { m_rev = rev; }

    const MojObject& GetAccountId() const { return m_accountId; }
    void SetAccountId(const MojObject& id) { m_accountId = id; }

    // Server configuration
    const std::string& GetServerUrl() const { return m_serverUrl; }
    void SetServerUrl(const std::string& url) { m_serverUrl = url; }

    const std::string& GetDomain() const { return m_domain; }
    void SetDomain(const std::string& domain) { m_domain = domain; }

    const std::string& GetUsername() const { return m_username; }
    void SetUsername(const std::string& username) { m_username = username; }

    // Credentials. Basic auth uses the password; modern auth (OAuth2) uses the
    // access token. ApplyCurlAuth() picks whichever is present (token wins).
    const std::string& GetPassword() const { return m_password; }
    void SetPassword(const std::string& password) { m_password = password; }

    // OAuth2 / modern auth (empty => fall back to Basic)
    const std::string& GetAccessToken() const { return m_accessToken; }
    void SetAccessToken(const std::string& t) { m_accessToken = t; }
    const std::string& GetRefreshToken() const { return m_refreshToken; }
    void SetRefreshToken(const std::string& t) { m_refreshToken = t; }
    long long GetTokenExpiry() const { return m_tokenExpiry; }
    void SetTokenExpiry(long long e) { m_tokenExpiry = e; }

    // Apply this account's auth to a CURL handle. THE single auth decision point:
    // Bearer header when an access token is set, else Basic (domain\user + password).
    // Appends the Authorization header to *headers for the Bearer case.
    void ApplyCurlAuth(CURL* curl, struct curl_slist** headers) const;

    // Protocol settings
    const std::string& GetProtocolVersion() const { return m_protocolVersion; }
    void SetProtocolVersion(const std::string& version) { m_protocolVersion = version; }

    const std::string& GetPolicyKey() const { return m_policyKey; }
    void SetPolicyKey(const std::string& key) { m_policyKey = key; }

    const std::string& GetDeviceId() const { return m_deviceId; }
    void SetDeviceId(const std::string& id) { m_deviceId = id; }

    const std::string& GetDeviceType() const { return m_deviceType; }
    void SetDeviceType(const std::string& type) { m_deviceType = type; }

    // Sync state
    const std::string& GetFolderSyncKey() const { return m_folderSyncKey; }
    void SetFolderSyncKey(const std::string& key) { m_folderSyncKey = key; }

    // Sync settings
    // syncFrequencyMins, as the email app's Account Settings store it and as
    // the other transports read it (EmailAccount): SYNC_PUSH for "as items
    // arrive", SYNC_MANUAL for no sync but the ones asked for, and otherwise
    // the minutes between two syncs.
    enum { SYNC_PUSH = -1, SYNC_MANUAL = 0 };
    int GetSyncFrequency() const { return m_syncFrequency; }
    void SetSyncFrequency(int freq) { m_syncFrequency = freq; }
    bool IsPush() const { return m_syncFrequency < 0; }
    // The minutes between two scheduled syncs, 0 when there are none.
    int GetSyncIntervalMins() const { return m_syncFrequency > 0 ? m_syncFrequency : 0; }

    // The record's EasConfigRev: the revision of the last change to one of
    // the settings in that revSet of the kind (0 when the record has none).
    long long GetConfigRev() const { return m_configRev; }
    void SetConfigRev(long long rev) { m_configRev = rev; }

    int GetSyncWindow() const { return m_syncWindow; }  // Days of email to sync
    void SetSyncWindow(int window) { m_syncWindow = window; }

    // Feature flags
    bool IsCalendarEnabled() const { return m_calendarEnabled; }
    void SetCalendarEnabled(bool enabled) { m_calendarEnabled = enabled; }

    bool IsContactsEnabled() const { return m_contactsEnabled; }
    void SetContactsEnabled(bool enabled) { m_contactsEnabled = enabled; }

    bool IsTasksEnabled() const { return m_tasksEnabled; }
    void SetTasksEnabled(bool enabled) { m_tasksEnabled = enabled; }

    // State flags
    bool IsInitialSync() const { return m_initialSync; }
    void SetInitialSync(bool initial) { m_initialSync = initial; }

    bool HasError() const { return m_hasError; }
    void SetHasError(bool error) { m_hasError = error; }

    const std::string& GetErrorText() const { return m_errorText; }
    void SetErrorText(const std::string& text) { m_errorText = text; }

    // Special-folder pointers. The LuneOS email app (and the notification/dashboard
    // layer) read these from the mail account record to render the folder list and
    // route messages; without at least inboxFolderId the account shows no folders.
    // Populated after FolderSync from the EAS default folder types.
    const MojObject& GetInboxFolderId() const { return m_inboxFolderId; }
    void SetInboxFolderId(const MojObject& id) { m_inboxFolderId = id; }
    const MojObject& GetDraftsFolderId() const { return m_draftsFolderId; }
    void SetDraftsFolderId(const MojObject& id) { m_draftsFolderId = id; }
    const MojObject& GetSentFolderId() const { return m_sentFolderId; }
    void SetSentFolderId(const MojObject& id) { m_sentFolderId = id; }
    const MojObject& GetTrashFolderId() const { return m_trashFolderId; }
    void SetTrashFolderId(const MojObject& id) { m_trashFolderId = id; }
    const MojObject& GetOutboxFolderId() const { return m_outboxFolderId; }
    void SetOutboxFolderId(const MojObject& id) { m_outboxFolderId = id; }

private:
    // Identifiers
    MojObject       m_id;
    MojObject       m_rev;
    MojObject       m_accountId;

    // Server config
    std::string     m_serverUrl;
    std::string     m_domain;
    std::string     m_username;

    // Credentials
    std::string     m_password;
    std::string     m_accessToken;
    std::string     m_refreshToken;
    long long       m_tokenExpiry;    // epoch seconds; 0 = unset

    // Protocol state
    std::string     m_protocolVersion;
    std::string     m_policyKey;
    std::string     m_deviceId;
    std::string     m_deviceType;
    std::string     m_folderSyncKey;

    // Sync settings
    int             m_syncFrequency;
    int             m_syncWindow;
    long long       m_configRev;

    // Feature flags
    bool            m_calendarEnabled;
    bool            m_contactsEnabled;
    bool            m_tasksEnabled;

    // State
    bool            m_initialSync;
    bool            m_hasError;
    std::string     m_errorText;

    // Special-folder pointers (folder _id values; undefined until FolderSync)
    MojObject       m_inboxFolderId;
    MojObject       m_draftsFolderId;
    MojObject       m_sentFolderId;
    MojObject       m_trashFolderId;
    MojObject       m_outboxFolderId;
};

#endif /* EASACCOUNT_H_ */

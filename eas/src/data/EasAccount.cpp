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

#include "data/EasAccount.h"

EasAccount::EasAccount()
    : m_tokenExpiry(0)
    , m_syncFrequency(SYNC_PUSH)
    , m_syncWindow(3)  // 3 days default
    , m_configRev(0)
    , m_calendarEnabled(true)
    , m_contactsEnabled(true)
    , m_tasksEnabled(true)
    , m_initialSync(true)
    , m_hasError(false)
{
}

EasAccount::~EasAccount()
{
}

void EasAccount::ApplyCurlAuth(CURL* curl, struct curl_slist** headers) const
{
    if (!m_accessToken.empty()) {
        // Modern auth (OAuth2): send the access token as a Bearer header. This is
        // what Office 365 / Outlook.com require now that Basic auth is disabled.
        std::string h = "Authorization: Bearer " + m_accessToken;
        *headers = curl_slist_append(*headers, h.c_str());
    } else {
        // Legacy Basic/NTLM: domain\username + password. Works against on-prem
        // Exchange and any server that still permits Basic auth.
        std::string credentials;
        if (!m_domain.empty()) {
            credentials = m_domain + "\\";
        }
        credentials += m_username;
        curl_easy_setopt(curl, CURLOPT_USERNAME, credentials.c_str());
        if (!m_password.empty()) {
            curl_easy_setopt(curl, CURLOPT_PASSWORD, m_password.c_str());
        }
        curl_easy_setopt(curl, CURLOPT_HTTPAUTH, CURLAUTH_BASIC | CURLAUTH_NTLM);
    }
}

MojErr EasAccount::FromDatabase(const MojObject& obj)
{
    bool found;

    // Get _id - returns bool, not MojErr
    obj.get("_id", m_id);
    obj.get("_rev", m_rev);

    // Get accountId - returns bool, not MojErr
    obj.get("accountId", m_accountId);

    // Server config
    MojString strVal;

    if (obj.get("serverUrl", strVal, found) == MojErrNone && found) {
        m_serverUrl = strVal.data();
    }
    if (obj.get("domain", strVal, found) == MojErrNone && found) {
        m_domain = strVal.data();
    }
    if (obj.get("username", strVal, found) == MojErrNone && found) {
        m_username = strVal.data();
    }

    // OAuth2 tokens (empty => ApplyCurlAuth falls back to Basic). Not encrypted at
    // rest — same gap as m_password, which isn't persisted here at all yet; TODO is
    // to move both through the Palm Credentials service like the other connectors
    // instead of db8, but round-tripping tokens is required now so a refresh_token
    // survives a service restart (mojomail-eas is killed/respawned routinely).
    if (obj.get("accessToken", strVal, found) == MojErrNone && found) {
        m_accessToken = strVal.data();
    }
    if (obj.get("refreshToken", strVal, found) == MojErrNone && found) {
        m_refreshToken = strVal.data();
    }
    MojInt64 tokenExpiry = 0;
    if (obj.get("tokenExpiry", tokenExpiry)) {
        m_tokenExpiry = tokenExpiry;
    }

    // Protocol state
    if (obj.get("protocolVersion", strVal, found) == MojErrNone && found) {
        m_protocolVersion = strVal.data();
    }
    if (obj.get("policyKey", strVal, found) == MojErrNone && found) {
        m_policyKey = strVal.data();
    }
    if (obj.get("deviceId", strVal, found) == MojErrNone && found) {
        m_deviceId = strVal.data();
    }
    if (obj.get("deviceType", strVal, found) == MojErrNone && found) {
        m_deviceType = strVal.data();
    }
    if (obj.get("folderSyncKey", strVal, found) == MojErrNone && found) {
        m_folderSyncKey = strVal.data();
    }

    // Special-folder pointers (MojObject ids)
    obj.get("inboxFolderId", m_inboxFolderId);
    obj.get("draftsFolderId", m_draftsFolderId);
    obj.get("sentFolderId", m_sentFolderId);
    obj.get("trashFolderId", m_trashFolderId);
    obj.get("outboxFolderId", m_outboxFolderId);

    // Sync settings - get for MojInt64 returns bool directly
    MojInt64 intVal;
    if (obj.get("syncFrequencyMins", intVal)) {
        m_syncFrequency = static_cast<int>(intVal);
    }
    if (obj.get("syncWindowDays", intVal)) {
        m_syncWindow = static_cast<int>(intVal);
    }
    if (obj.get("EasConfigRev", intVal)) {
        m_configRev = intVal;
    }

    // Feature flags - get for bool returns bool directly, no found param
    bool boolVal;
    if (obj.get("calendarEnabled", boolVal)) {
        m_calendarEnabled = boolVal;
    }
    if (obj.get("contactsEnabled", boolVal)) {
        m_contactsEnabled = boolVal;
    }
    if (obj.get("tasksEnabled", boolVal)) {
        m_tasksEnabled = boolVal;
    }

    // State
    if (obj.get("initialSync", boolVal)) {
        m_initialSync = boolVal;
    }
    if (obj.get("hasError", boolVal)) {
        m_hasError = boolVal;
    }
    if (obj.get("errorText", strVal, found) == MojErrNone && found) {
        m_errorText = strVal.data();
    }

    return MojErrNone;
}

MojErr EasAccount::ToDatabase(MojObject& obj) const
{
    MojErr err;

    // _kind for db8
    err = obj.putString("_kind", "com.palm.eas.account:1");
    MojErrCheck(err);

    // IDs
    // A record that exists is merged into (DatabaseInterface::SaveAccount()),
    // so it carries no _rev: what somebody else wrote since it was read is
    // not a conflict, it is kept.
    const bool update = !m_id.undefined();
    if (update) {
        err = obj.put("_id", m_id);
        MojErrCheck(err);
    }
    if (!m_accountId.undefined()) {
        err = obj.put("accountId", m_accountId);
        MojErrCheck(err);
    }

    // Server config
    err = obj.putString("serverUrl", m_serverUrl.c_str());
    MojErrCheck(err);
    err = obj.putString("domain", m_domain.c_str());
    MojErrCheck(err);
    err = obj.putString("username", m_username.c_str());
    MojErrCheck(err);

    // OAuth2 tokens (see FromDatabase for the persistence-location TODO).
    err = obj.putString("accessToken", m_accessToken.c_str());
    MojErrCheck(err);
    err = obj.putString("refreshToken", m_refreshToken.c_str());
    MojErrCheck(err);
    err = obj.putInt("tokenExpiry", m_tokenExpiry);
    MojErrCheck(err);

    // Protocol state
    err = obj.putString("protocolVersion", m_protocolVersion.c_str());
    MojErrCheck(err);
    err = obj.putString("policyKey", m_policyKey.c_str());
    MojErrCheck(err);
    err = obj.putString("deviceId", m_deviceId.c_str());
    MojErrCheck(err);
    err = obj.putString("deviceType", m_deviceType.c_str());
    MojErrCheck(err);
    err = obj.putString("folderSyncKey", m_folderSyncKey.c_str());
    MojErrCheck(err);

    // Sync settings. They are the user's: the email app's Account Settings
    // write them into the record, and this service only reads them. Written
    // when the record is created, and never after, so that a save with what
    // was read earlier cannot take a setting back.
    if (!update) {
        err = obj.putInt("syncFrequencyMins", m_syncFrequency);
        MojErrCheck(err);
        err = obj.putInt("syncWindowDays", m_syncWindow);
        MojErrCheck(err);
    }

    // Feature flags
    err = obj.putBool("calendarEnabled", m_calendarEnabled);
    MojErrCheck(err);
    err = obj.putBool("contactsEnabled", m_contactsEnabled);
    MojErrCheck(err);
    err = obj.putBool("tasksEnabled", m_tasksEnabled);
    MojErrCheck(err);

    // State
    err = obj.putBool("initialSync", m_initialSync);
    MojErrCheck(err);
    err = obj.putBool("hasError", m_hasError);
    MojErrCheck(err);
    err = obj.putString("errorText", m_errorText.c_str());
    MojErrCheck(err);

    // Special-folder pointers (read by the email app to render folders). Only
    // emit the ones we have resolved so we don't overwrite them with null.
    if (!m_inboxFolderId.undefined())  { err = obj.put("inboxFolderId",  m_inboxFolderId);  MojErrCheck(err); }
    if (!m_draftsFolderId.undefined()) { err = obj.put("draftsFolderId", m_draftsFolderId); MojErrCheck(err); }
    if (!m_sentFolderId.undefined())   { err = obj.put("sentFolderId",   m_sentFolderId);   MojErrCheck(err); }
    if (!m_trashFolderId.undefined())  { err = obj.put("trashFolderId",  m_trashFolderId);  MojErrCheck(err); }
    if (!m_outboxFolderId.undefined()) { err = obj.put("outboxFolderId", m_outboxFolderId); MojErrCheck(err); }

    return MojErrNone;
}

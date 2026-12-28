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

#include "data/EasEmailAdapter.h"
#include <ctime>
#include <cstring>
#include <sstream>

// Must be the EAS-specific EXTENDING subkind ("com.palm.email.eas:1", registered
// on-device at /etc/palm/db/kinds/com.palm.email.eas, extends com.palm.email:1) —
// puts should always target the most-derived kind; db8's `extends` relationship is
// what makes the object also queryable/indexed via the generic com.palm.email:1
// kind the Email app itself reads from. Putting directly against the base kind
// bypasses the EAS-specific indexes (SyncLocalChanges, AutoDownload, etc.).
const char* const EasEmailAdapter::EAS_EMAIL_KIND = "com.palm.email.eas:1";
// Must be "serverId" — the real on-device com.palm.email.eas:1 kind's
// SyncExistingObjects index is {folderId, serverId}; a different field name here
// means every dedup/existing-object lookup (and DatabaseInterface::
// DeleteItemByServerId's query) would silently never match.
const char* const EasEmailAdapter::SERVER_ID = "serverId";
const char* const EasEmailAdapter::SYNC_KEY = "easSyncKey";
const char* const EasEmailAdapter::CONVERSATION_ID = "easConversationId";
const char* const EasEmailAdapter::TRANSIENT_BODY_DATA = "_easBodyData";
const char* const EasEmailAdapter::TRANSIENT_BODY_MIME = "_easBodyMime";

EasEmailAdapter::EasEmailAdapter()
{
}

EasEmailAdapter::~EasEmailAdapter()
{
}

void EasEmailAdapter::ParseFromEas(const MojObject& easData, MojObject& dbObj)
{
    MojErr err;
    bool found;

    // Set kind
    err = dbObj.putString("_kind", EAS_EMAIL_KIND);

    // Server ID (required for tracking)
    MojString serverId;
    if (easData.get("serverId", serverId, found) == MojErrNone && found) {
        dbObj.putString(SERVER_ID, serverId.data());
    }

    // Subject
    MojString subject;
    if (easData.get("subject", subject, found) == MojErrNone && found) {
        dbObj.putString("subject", subject.data());
    }

    // Date received
    MojString dateStr;
    if (easData.get("dateReceived", dateStr, found) == MojErrNone && found) {
        int64_t timestamp = ParseEasDate(dateStr.data());
        dbObj.putInt("timestamp", timestamp);
    }

    // From address
    MojString from;
    if (easData.get("from", from, found) == MojErrNone && found) {
        MojObject fromObj;
        ParseAddress(from.data(), fromObj);
        dbObj.put("from", fromObj);
    }

    // To addresses
    MojString to;
    if (easData.get("to", to, found) == MojErrNone && found) {
        MojObject toArray;
        ParseAddressList(to.data(), toArray);
        dbObj.put("to", toArray);
    }

    // CC addresses
    MojString cc;
    if (easData.get("cc", cc, found) == MojErrNone && found) {
        MojObject ccArray;
        ParseAddressList(cc.data(), ccArray);
        dbObj.put("cc", ccArray);
    }

    // Read flag - bool get returns bool directly
    bool read = false;
    if (easData.get("read", read)) {
        MojObject flags;
        flags.putBool("read", read);
        dbObj.put("flags", flags);
    }

    // Importance (0=low, 1=normal, 2=high) - int64 get returns bool directly
    MojInt64 importance = 1;
    if (easData.get("importance", importance)) {
        MojString priority;
        switch (importance) {
            case 0: priority.assign("low"); break;
            case 2: priority.assign("high"); break;
            default: priority.assign("normal"); break;
        }
        dbObj.putString("priority", priority.data());
    }

    // Body content. The Email app renders the body from a file on disk
    // (parts[].path + mimeType, part type "body"), not from inline content, and a
    // large/HTML body inlined in the db8 object breaks the put with "invalid json".
    // So stash the raw body + mime as transient fields and let SyncCommand write
    // the file and build the real part; also derive the list preview ("summary").
    MojString body;
    if (easData.get("body", body, found) == MojErrNone && found) {
        MojInt64 bodyType = 1;
        easData.get("bodyType", bodyType);

        // 1=plain, 2=HTML, 3=RTF, 4=MIME. We only render text; treat HTML as
        // text/html and everything else as text/plain.
        const bool isHtml = (bodyType == 2);
        const char* mimeType = isHtml ? "text/html" : "text/plain";

        dbObj.putString(TRANSIENT_BODY_DATA, body.data());
        dbObj.putString(TRANSIENT_BODY_MIME, mimeType);

        std::string summary = MakeSummary(std::string(body.data(), body.length()), isHtml);
        dbObj.putString("summary", summary.c_str());
    }

    // Truncated flag - bool get returns bool directly
    bool truncated = false;
    if (easData.get("truncated", truncated)) {
        dbObj.putBool("bodyTruncated", truncated);
    }

    // Message class (for meeting requests, etc.)
    MojString msgClass;
    if (easData.get("messageClass", msgClass, found) == MojErrNone && found) {
        dbObj.putString("messageClass", msgClass.data());
    }
}

void EasEmailAdapter::SerializeToEas(const MojObject& dbObj, MojObject& easData)
{
    MojErr err;
    bool found;

    // Server ID
    MojString serverId;
    if (dbObj.get(SERVER_ID, serverId, found) == MojErrNone && found) {
        easData.putString("serverId", serverId.data());
    }

    // Flags (read status) - MojObject get returns bool directly
    MojObject flags;
    if (dbObj.get("flags", flags)) {
        SerializeFlags(flags, easData);
    }
}

void EasEmailAdapter::ParseFlags(const MojObject& easData, MojObject& flags)
{
    // Read flag - bool get returns bool directly
    bool read = false;
    if (easData.get("read", read)) {
        flags.putBool("read", read);
    }

    // Flagged (starred) - EAS uses Flag element
    // For simplicity, check for flagStatus - int64 get returns bool directly
    MojInt64 flagStatus = 0;
    if (easData.get("flagStatus", flagStatus)) {
        flags.putBool("flagged", flagStatus == 2);  // 2 = flagged
    }
}

void EasEmailAdapter::SerializeFlags(const MojObject& flags, MojObject& easData)
{
    // Read flag - bool get returns bool directly
    bool read = false;
    if (flags.get("read", read)) {
        easData.putBool("read", read);
    }

    // Flagged status - bool get returns bool directly
    bool flagged = false;
    if (flags.get("flagged", flagged)) {
        easData.putInt("flagStatus", flagged ? 2 : 0);
    }
}

void EasEmailAdapter::ParseAddress(const std::string& address, MojObject& addrObj)
{
    // Parse RFC 2822 address format: "Display Name" <email@domain.com>
    // or just: email@domain.com

    std::string displayName;
    std::string email;

    size_t ltPos = address.find('<');
    size_t gtPos = address.find('>');

    if (ltPos != std::string::npos && gtPos != std::string::npos && gtPos > ltPos) {
        // Has display name
        email = address.substr(ltPos + 1, gtPos - ltPos - 1);
        displayName = address.substr(0, ltPos);
        
        // Trim whitespace and quotes from display name
        size_t start = displayName.find_first_not_of(" \t\"");
        size_t end = displayName.find_last_not_of(" \t\"");
        if (start != std::string::npos && end != std::string::npos) {
            displayName = displayName.substr(start, end - start + 1);
        }
    } else {
        // Just email
        email = address;
        // Trim whitespace
        size_t start = email.find_first_not_of(" \t");
        size_t end = email.find_last_not_of(" \t");
        if (start != std::string::npos && end != std::string::npos) {
            email = email.substr(start, end - start + 1);
        }
    }

    addrObj.putString("addr", email.c_str());
    if (!displayName.empty()) {
        addrObj.putString("name", displayName.c_str());
    }
}

void EasEmailAdapter::ParseAddressList(const std::string& addresses, MojObject& addrArray)
{
    // Split by comma, handling quoted strings
    std::string current;
    bool inQuotes = false;
    bool inAngleBrackets = false;

    for (size_t i = 0; i < addresses.length(); i++) {
        char c = addresses[i];

        if (c == '"') {
            inQuotes = !inQuotes;
            current += c;
        } else if (c == '<') {
            inAngleBrackets = true;
            current += c;
        } else if (c == '>') {
            inAngleBrackets = false;
            current += c;
        } else if (c == ',' && !inQuotes && !inAngleBrackets) {
            // End of address
            if (!current.empty()) {
                MojObject addrObj;
                ParseAddress(current, addrObj);
                addrArray.push(addrObj);
                current.clear();
            }
        } else {
            current += c;
        }
    }

    // Add last address
    if (!current.empty()) {
        MojObject addrObj;
        ParseAddress(current, addrObj);
        addrArray.push(addrObj);
    }
}

int64_t EasEmailAdapter::ParseEasDate(const std::string& dateStr)
{
    // Parse EAS date format: 2024-01-15T10:30:00.000Z
    struct tm tm = {};
    int msec = 0;

    // Try full format with milliseconds
    int parsed = sscanf(dateStr.c_str(), "%d-%d-%dT%d:%d:%d.%dZ",
                        &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                        &tm.tm_hour, &tm.tm_min, &tm.tm_sec, &msec);

    if (parsed < 6) {
        // Try without milliseconds
        parsed = sscanf(dateStr.c_str(), "%d-%d-%dT%d:%d:%dZ",
                        &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                        &tm.tm_hour, &tm.tm_min, &tm.tm_sec);
    }

    if (parsed >= 6) {
        tm.tm_year -= 1900;  // years since 1900
        tm.tm_mon -= 1;      // 0-based month

        // Convert to timestamp (UTC)
        time_t timestamp = timegm(&tm);
        return static_cast<int64_t>(timestamp) * 1000 + msec;
    }

    return 0;
}

std::string EasEmailAdapter::MakeSummary(const std::string& body, bool isHtml)
{
    static const size_t kMaxSummary = 256;

    std::string out;
    out.reserve(kMaxSummary + 16);

    bool inTag = false;
    bool lastWasSpace = true;  // trim leading whitespace

    for (size_t i = 0; i < body.length() && out.length() < kMaxSummary; ++i) {
        char c = body[i];

        if (isHtml) {
            if (c == '<') { inTag = true; continue; }
            if (c == '>') { inTag = false; c = ' '; }
            if (inTag) { continue; }
            // Decode the handful of entities worth showing in a preview.
            if (c == '&') {
                size_t semi = body.find(';', i);
                if (semi != std::string::npos && semi - i <= 6) {
                    std::string ent = body.substr(i + 1, semi - i - 1);
                    i = semi;
                    if (ent == "amp") c = '&';
                    else if (ent == "lt") c = '<';
                    else if (ent == "gt") c = '>';
                    else if (ent == "quot") c = '"';
                    else if (ent == "apos" || ent == "#39") c = '\'';
                    else { c = ' '; }  // nbsp and anything else -> space
                }
            }
        }

        // Collapse whitespace runs to single spaces, and drop any other control
        // character (keeping UTF-8 high bytes) so the snippet is valid JSON for
        // the db8 put. 0x80+ bytes are negative as signed char, so compare as
        // unsigned.
        unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20 || uc == 0x7f) {
            if (lastWasSpace) { continue; }
            out += ' ';
            lastWasSpace = true;
        } else {
            out += c;
            lastWasSpace = false;
        }
    }

    // Truncation may have cut a multibyte UTF-8 character in half; drop any
    // partial trailing sequence so the snippet stays valid UTF-8 (and therefore
    // valid JSON -- an invalid string fails the whole db8 put with -3969).
    size_t n = out.size();
    size_t cont = 0;
    while (cont < n && (static_cast<unsigned char>(out[n - 1 - cont]) & 0xC0) == 0x80) {
        ++cont;  // count trailing continuation bytes (10xxxxxx)
    }
    if (cont < n) {
        unsigned char lead = static_cast<unsigned char>(out[n - 1 - cont]);
        size_t need = (lead >= 0xF0) ? 4 : (lead >= 0xE0) ? 3 : (lead >= 0xC0) ? 2 : 1;
        if (need > 1 && cont + 1 < need) {
            out.erase(n - 1 - cont);  // incomplete char: drop the lead + its continuations
        }
    }

    // Trim a trailing space.
    if (!out.empty() && out[out.length() - 1] == ' ') {
        out.erase(out.length() - 1);
    }
    return out;
}

std::string EasEmailAdapter::FormatEasDate(int64_t timestamp)
{
    time_t secs = timestamp / 1000;
    int msec = timestamp % 1000;

    struct tm tm;
    gmtime_r(&secs, &tm);

    char buf[96];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec, msec);

    return buf;
}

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

#include "commands/GalSearchCommand.h"
#include "EasClient.h"
#include "wbxml/WbxmlEncoder.h"
#include "wbxml/WbxmlParser.h"
#include "wbxml/EasTagCode.h"

#include <cstdio>
#include <cstdlib>
#include <string>

MojLogger GalSearchCommand::s_log("com.palm.eas.command.galsearch");

/**
 * Response handler for parsing the Search/GAL WBXML response.
 *
 * Walks <Search><Response><Store>... collecting one GalContact per <Result>'s
 * <Properties> block (GAL-namespace fields), plus the Search-level and Store-level
 * <Status> and the <Total> count. Mirrors SyncCommand::ResponseHandler's
 * current-tag + in-scope-flag approach.
 */
class GalSearchCommand::ResponseHandler : public WbxmlContentHandler
{
public:
    ResponseHandler(GalSearchCommand& cmd)
        : m_cmd(cmd)
        , m_inResponse(false)
        , m_inStore(false)
        , m_inResult(false)
        , m_inProperties(false)
        , m_currentTag(0)
    {
    }

    void StartElement(EasTagCode::EasTag tag)
    {
        m_currentTag = tag;

        switch (tag) {
            case EasTagCode::Search_Response:
                m_inResponse = true;
                break;
            case EasTagCode::Search_Store:
                m_inStore = true;
                break;
            case EasTagCode::Search_Result:
                m_inResult = true;
                m_current = GalContact();
                break;
            case EasTagCode::Search_Properties:
                m_inProperties = true;
                break;
            default:
                break;
        }
    }

    void EndElement(EasTagCode::EasTag tag)
    {
        switch (tag) {
            case EasTagCode::Search_Result:
                // Keep any entry that carried at least a name or an address.
                if (!m_current.displayName.empty() ||
                    !m_current.emailAddress.empty()) {
                    m_cmd.m_results.push_back(m_current);
                }
                m_inResult = false;
                break;
            case EasTagCode::Search_Properties:
                m_inProperties = false;
                break;
            case EasTagCode::Search_Store:
                m_inStore = false;
                break;
            case EasTagCode::Search_Response:
                m_inResponse = false;
                break;
            default:
                break;
        }
        m_currentTag = 0;
    }

    void Text(const std::string& text)
    {
        // Status appears twice with the same token (0x0F0C): once directly under
        // <Search> (overall status) and once under <Store> (store status).
        if (m_currentTag == EasTagCode::Search_Status) {
            if (m_inStore && !m_inResult) {
                m_cmd.m_storeStatus = atoi(text.c_str());
            } else if (!m_inStore) {
                m_cmd.m_status = atoi(text.c_str());
            }
            return;
        }

        if (m_currentTag == EasTagCode::Search_Total) {
            m_cmd.m_total = atoi(text.c_str());
            return;
        }

        // GAL-namespace fields live inside <Result><Properties>.
        if (m_inProperties && m_inResult) {
            switch (m_currentTag) {
                case EasTagCode::GAL_DisplayName:
                    m_current.displayName = text;
                    break;
                case EasTagCode::GAL_EmailAddress:
                    m_current.emailAddress = text;
                    break;
                case EasTagCode::GAL_FirstName:
                    m_current.firstName = text;
                    break;
                case EasTagCode::GAL_LastName:
                    m_current.lastName = text;
                    break;
                case EasTagCode::GAL_Company:
                    m_current.company = text;
                    break;
                case EasTagCode::GAL_Title:
                    m_current.title = text;
                    break;
                case EasTagCode::GAL_Office:
                    m_current.office = text;
                    break;
                case EasTagCode::GAL_Alias:
                    m_current.alias = text;
                    break;
                case EasTagCode::GAL_Phone:
                    m_current.phone = text;
                    break;
                case EasTagCode::GAL_HomePhone:
                    m_current.homePhone = text;
                    break;
                case EasTagCode::GAL_MobilePhone:
                    m_current.mobilePhone = text;
                    break;
                default:
                    break;
            }
        }
    }

    void OpaqueData(const std::vector<unsigned char>& data)
    {
        (void)data;
    }

private:
    GalSearchCommand&   m_cmd;
    bool                m_inResponse;
    bool                m_inStore;
    bool                m_inResult;
    bool                m_inProperties;
    EasTagCode::EasTag  m_currentTag;
    GalContact          m_current;
};

GalSearchCommand::GalSearchCommand(EasClient& client,
                                   MojServiceMessage* msg,
                                   const std::string& query,
                                   int limit)
    // HighPriority: a GAL lookup is a user waiting on the To:/search field, so it
    // jumps ahead of queued background Sync/Ping work in the command manager.
    : EasNetworkCommand(client, EasCommandType::Search, HighPriority)
    , m_msg(msg)
    , m_query(query)
    , m_limit(limit)
    , m_status(0)
    , m_storeStatus(0)
    , m_total(0)
    , m_replied(false)
{
}

GalSearchCommand::~GalSearchCommand()
{
    // Safety net: never leave the bus caller hanging if the command is torn down
    // without a reply (e.g. the client shuts down before the query runs).
    if (!m_replied && m_msg.get()) {
        m_msg->replyError(MojErrInternal, "GAL search did not complete");
    }
}

void GalSearchCommand::Run()
{
    MojLogInfo(s_log, "Running GAL search: query='%s' limit=%d",
               m_query.c_str(), m_limit);
    m_running = true;

    if (m_query.empty()) {
        ReplyError(MailError::INTERNAL_ERROR, "Empty GAL query");
        Complete();
        return;
    }
    if (m_limit < 1) {
        m_limit = 1;
    }

    // The account (server URL + bearer token) must be loaded before we can build a
    // request URL or authenticate — GetClient() has it by the time the state
    // machine dispatches us on a warm/just-loaded client, but guard anyway.
    if (!GetClient().HasAccount()) {
        ReplyError(MailError::INTERNAL_ERROR, "Account not ready for GAL search");
        Complete();
        return;
    }

    // Clear previous results
    m_results.clear();
    m_status = 0;
    m_storeStatus = 0;
    m_total = 0;

    WbxmlEncoder encoder;
    GenerateSearchRequest(encoder);

    SendRequest(encoder.GetWbxml());
}

void GalSearchCommand::GenerateSearchRequest(WbxmlEncoder& encoder)
{
    // <Search>
    //   <Store>
    //     <Name>GAL</Name>
    //     <Query>bob</Query>
    //     <Options>
    //       <Range>0-99</Range>
    //     </Options>
    //   </Store>
    // </Search>
    encoder.StartTag(EasTagCode::Search_Search);
    encoder.StartTag(EasTagCode::Search_Store);

    encoder.Text(EasTagCode::Search_Name, "GAL");
    encoder.Text(EasTagCode::Search_Query, m_query);

    encoder.StartTag(EasTagCode::Search_Options);
    // Range is zero-based and inclusive: a limit of N asks for rows 0..N-1.
    char range[32];
    snprintf(range, sizeof(range), "0-%d", m_limit - 1);
    encoder.Text(EasTagCode::Search_Range, range);
    encoder.EndTag(EasTagCode::Search_Options);

    encoder.EndTag(EasTagCode::Search_Store);
    encoder.EndTag(EasTagCode::Search_Search);
}

void GalSearchCommand::HandleHttpResponse(int statusCode,
                                          const std::vector<unsigned char>& body)
{
    MojLogInfo(s_log, "GAL search HTTP response: %d, body size: %zu",
               statusCode, body.size());

    if (statusCode != 200) {
        char msg[64];
        snprintf(msg, sizeof(msg), "GAL search failed with HTTP %d", statusCode);
        ReplyError(MailError::INTERNAL_ERROR, msg);
        Complete();
        return;
    }

    if (body.empty()) {
        ReplyError(MailError::INTERNAL_ERROR, "Empty GAL search response");
        Complete();
        return;
    }

    ResponseHandler handler(*this);
    WbxmlParser parser(handler);

    if (!parser.HandleInput(reinterpret_cast<const char*>(body.data()),
                            static_cast<unsigned int>(body.size()))) {
        ReplyError(MailError::INTERNAL_ERROR, "Failed to parse GAL search response");
        Complete();
        return;
    }

    MojLogInfo(s_log, "GAL search parsed: status=%d storeStatus=%d results=%zu total=%d",
               m_status, m_storeStatus, m_results.size(), m_total);

    // EAS Search success status is 1. Some servers omit the top-level <Status>
    // (leaving it 0) but still return results — accept that too.
    bool ok = (m_status == 1) ||
              (m_status == 0 && (m_storeStatus == 1 || !m_results.empty()));
    if (!ok) {
        char msg[80];
        snprintf(msg, sizeof(msg), "GAL search returned status %d (store %d)",
                 m_status, m_storeStatus);
        ReplyError(MailError::INTERNAL_ERROR, msg);
        Complete();
        return;
    }

    SendResults();
    Complete();
}

namespace {

// Put a string field only when non-empty (mirrors the original
// EasGalContactAdapter::PutString, which skipped empty values).
void PutIfSet(MojObject& obj, const MojChar* key, const std::string& value)
{
    if (!value.empty()) {
        obj.putString(key, value.c_str());
    }
}

// Push a {value, type} entry (webOS contact shape) when the value is non-empty.
// Mirrors the original EasGalContactAdapter::PushObject.
void PushTyped(MojObject& arr, const std::string& value, const MojChar* type)
{
    if (value.empty()) {
        return;
    }
    MojObject item;
    item.putString(_T("value"), value.c_str());
    item.putString(_T("type"), type);
    arr.push(item);
}

} // namespace

void GalSearchCommand::SendResults()
{
    if (m_replied || !m_msg.get()) {
        return;
    }

    // Explicit array so an empty result set serializes as "results": [] rather
    // than a null/undefined value.
    MojObject results(MojObject::TypeArray);
    for (size_t i = 0; i < m_results.size(); ++i) {
        const GalContact& c = m_results[i];
        MojObject entry;

        // webOS contact shape, matching the original EasGalContactAdapter so the
        // enyo addressing framework (AddressingList/GalService) accepts the rows:
        // it filters results by addressType, checking inPerson["emails"].length,
        // and reads name/company/title from these keys.
        PutIfSet(entry, "displayName",  c.displayName);
        PutIfSet(entry, "givenName",    c.firstName);
        PutIfSet(entry, "familyName",   c.lastName);
        PutIfSet(entry, "companyName",  c.company);
        PutIfSet(entry, "jobTitle",     c.title);

        MojObject emails(MojObject::TypeArray);
        PushTyped(emails, c.emailAddress, _T("work"));
        if (emails.size() > 0) {
            entry.put(_T("emails"), emails);
        }

        MojObject phones(MojObject::TypeArray);
        PushTyped(phones, c.homePhone,   _T("home"));
        PushTyped(phones, c.mobilePhone, _T("mobile"));
        PushTyped(phones, c.phone,       _T("work"));
        if (phones.size() > 0) {
            entry.put(_T("phoneNumbers"), phones);
        }

        // Keep the flat fields too (harmless, and handy for non-UI consumers that
        // query searchGal directly).
        PutIfSet(entry, "emailAddress", c.emailAddress);
        PutIfSet(entry, "office",       c.office);
        PutIfSet(entry, "alias",        c.alias);

        results.push(entry);
    }

    MojObject reply;
    reply.putBool("returnValue", true);
    reply.put("results", results);
    reply.putInt("count", static_cast<int>(m_results.size()));
    // <Total> is the full match count on the server; fall back to the number we
    // actually parsed when the server did not send it.
    reply.putInt("total", m_total > 0 ? m_total : static_cast<int>(m_results.size()));

    m_msg->reply(reply);
    m_replied = true;
}

void GalSearchCommand::ReplyError(MailError::ErrorCode error,
                                  const std::string& message)
{
    MojLogError(s_log, "GAL search error %d: %s", (int)error, message.c_str());
    if (m_replied || !m_msg.get()) {
        return;
    }

    MojObject reply;
    reply.putBool("returnValue", false);
    reply.putInt("errorCode", error);
    reply.putString("errorText", message.c_str());
    m_msg->reply(reply);
    m_replied = true;
}

void GalSearchCommand::Failure(MailError::ErrorCode error, const std::string& message)
{
    // Transport-level failure (CURL error etc.) routed here by SendRequest. Make
    // sure the bus caller gets the error before the base bookkeeping runs.
    ReplyError(error, message);
    EasNetworkCommand::Failure(error, message);
    Complete();
}

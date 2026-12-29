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

#include "commands/SyncCommand.h"
#include "EasClient.h"
#include "wbxml/WbxmlEncoder.h"
#include "wbxml/WbxmlParser.h"
#include "wbxml/EasTagCode.h"
#include "data/EasEmailAdapter.h"
#include "data/EasEventAdapter.h"
#include "data/EasContactAdapter.h"
#include "data/EasTaskAdapter.h"
#include "data/DatabaseInterface.h"
#include "data/DatabaseAdapter.h"   // email-common: GetNextPage() db8 paging helper

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>

MojLogger SyncCommand::s_log("com.palm.eas.command.sync");

namespace {
// Local changes sent in one Sync request.
// How many rows changed during a sync the folder record names for the next
// one; a find by _id returns at most 500 rows.
static const size_t kMaxPendingRows = 400;

#ifndef EAS_UPLOAD_BATCH
#define EAS_UPLOAD_BATCH 50
#endif
const size_t kUploadBatch = EAS_UPLOAD_BATCH;
}

namespace {

// Root for on-disk EAS message bodies. Everything on LuneOS runs as root, so a
// plain file here is readable by the Email app's webview, which renders the body
// from parts[].path -- not from inline content.
const char* const kBodyRoot = "/var/lib/mojomail-eas/bodies";

void MakeDirs(const std::string& path)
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

std::string SanitizeFileName(const std::string& in)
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
        out = "body";
    }
    return out;
}

// One parsed <airsyncbase:Attachment>. Kept as a plain struct (not a MojObject)
// so BuildDbObject only ever writes fields out, never reads typed ints back.
struct AttachmentInfo {
    std::string fileRef;      // airsyncbase:FileReference (used to download later)
    std::string contentId;    // airsyncbase:ContentId (for cid: inline images)
    std::string mimeType;     // airsyncbase:ContentType
    std::string displayName;  // airsyncbase:DisplayName
    bool        isInline;     // airsyncbase:IsInline
    int         method;       // airsyncbase:Method
    int         estimatedSize;// airsyncbase:EstimatedDataSize
    AttachmentInfo() : isInline(false), method(0), estimatedSize(0) {}
};

// Turn ParseFromEas's transient body fields into an on-disk "body" part the Email
// app can render (parts[].path + mimeType, type "body"). No-op when there is no
// body. Always removes the transients so they are never persisted, and keeping
// the (potentially large/invalid-JSON) body out of the db8 object avoids the
// "invalid json" put failures seen when it was stored inline.
void WriteBodyPartToFile(MojObject& dbObj, const MojObject& accountId,
                         const MojObject& folderId)
{
    bool found = false;

    MojString bodyData;
    if (dbObj.get(EasEmailAdapter::TRANSIENT_BODY_DATA, bodyData, found) != MojErrNone || !found) {
        return;
    }

    MojString bodyMime;
    dbObj.get(EasEmailAdapter::TRANSIENT_BODY_MIME, bodyMime, found);
    std::string mime = (found && bodyMime.length())
                       ? std::string(bodyMime.data(), bodyMime.length())
                       : std::string("text/plain");

    MojString serverId;
    dbObj.get(EasEmailAdapter::SERVER_ID, serverId, found);

    MojString accIdStr, folderIdStr;
    accountId.stringValue(accIdStr);
    folderId.stringValue(folderIdStr);

    std::string dir = std::string(kBodyRoot) + "/" +
                      SanitizeFileName(std::string(accIdStr.data(), accIdStr.length()));
    MakeDirs(dir);

    std::string base = SanitizeFileName(std::string(folderIdStr.data(), folderIdStr.length())) +
                       "_" + SanitizeFileName(std::string(serverId.data(), serverId.length()));
    const char* ext = (mime == "text/html") ? "html" : "txt";
    std::string path = dir + "/" + base + "." + ext;

    FILE* f = fopen(path.c_str(), "wb");
    if (f) {
        if (bodyData.length() > 0) {
            fwrite(bodyData.data(), 1, bodyData.length(), f);
        }
        fclose(f);

        MojObject part;
        part.putString("type", "body");
        part.putString("mimeType", mime.c_str());
        part.putString("path", path.c_str());

        MojObject parts;
        parts.push(part);
        dbObj.put("parts", parts);
    }

    // Never persist the raw body in the db8 object.
    dbObj.del(EasEmailAdapter::TRANSIENT_BODY_DATA, found);
    dbObj.del(EasEmailAdapter::TRANSIENT_BODY_MIME, found);
}

} // namespace

/**
 * Response handler for parsing Sync WBXML response
 *
 * Sync responses have this structure:
 * <Sync>
 *   <Collections>
 *     <Collection>
 *       <Class>Email</Class>
 *       <SyncKey>1234567890</SyncKey>
 *       <CollectionId>5</CollectionId>
 *       <Status>1</Status>
 *       <MoreAvailable/>
 *       <Commands>
 *         <Add>
 *           <ServerId>5:123</ServerId>
 *           <ApplicationData>...</ApplicationData>
 *         </Add>
 *         <Change>...</Change>
 *         <Delete><ServerId>5:456</ServerId></Delete>
 *       </Commands>
 *     </Collection>
 *   </Collections>
 * </Sync>
 */
class SyncCommand::ResponseHandler : public WbxmlContentHandler
{
public:
    ResponseHandler(SyncCommand& cmd)
        : m_cmd(cmd)
        , m_inCollection(false)
        , m_inCommands(false)
        , m_inResponses(false)
        , m_inAdd(false)
        , m_inChange(false)
        , m_inDelete(false)
        , m_inApplicationData(false)
        , m_inAttachments(false)
        , m_inAttachment(false)
        , m_inRecurrence(false)
        , m_inAttendees(false)
        , m_inAttendee(false)
        , m_inLocation(false)
        , m_respStatus(0)
        , m_currentTag(0)
    {
    }

    void StartElement(EasTagCode::EasTag tag)
    {
        m_currentTag = tag;

        if (m_inResponses && (tag == EasTagCode::AirSync_Add || tag == EasTagCode::AirSync_Change ||
                              tag == EasTagCode::AirSync_Delete || tag == EasTagCode::AirSync_Fetch)) {
            m_respClientId.clear();
            m_respServerId.clear();
            m_respStatus = 0;
        }

        switch (tag) {
            case EasTagCode::AirSync_Collection:
                m_inCollection = true;
                break;
            case EasTagCode::AirSync_Commands:
                m_inCommands = true;
                break;
            case EasTagCode::AirSync_Responses:
                m_inResponses = true;
                break;
            case EasTagCode::AirSyncBase_Location:
                m_inLocation = true;
                break;
            case EasTagCode::AirSync_Add:
                m_inAdd = true;
                ResetItemState();
                break;
            case EasTagCode::AirSync_Change:
                m_inChange = true;
                ResetItemState();
                break;
            case EasTagCode::AirSync_Delete:
                m_inDelete = true;
                m_currentServerId.clear();
                break;
            case EasTagCode::AirSync_ApplicationData:
                m_inApplicationData = true;
                break;
            case EasTagCode::AirSyncBase_Attachments:
                m_inAttachments = true;
                break;
            case EasTagCode::AirSyncBase_Attachment:
                m_inAttachment = true;
                m_currentAttachment = AttachmentInfo();
                break;
            case EasTagCode::AirSync_MoreAvailable:
                m_cmd.m_moreAvailable = true;
                break;

            // Calendar sub-structures: start a fresh container that the matching
            // EndElement attaches to m_currentItem.
            case EasTagCode::Calendar_Recurrence:
                m_inRecurrence = true;
                m_recurrence = MojObject();
                break;
            case EasTagCode::Calendar_Attendees:
                m_inAttendees = true;
                m_attendees = MojObject();
                break;
            case EasTagCode::Calendar_Attendee:
                m_inAttendee = true;
                m_attendee = MojObject();
                break;

            default:
                break;
        }
    }

    void EndElement(EasTagCode::EasTag tag)
    {
        switch (tag) {
            case EasTagCode::AirSync_Collection:
                m_inCollection = false;
                break;
            case EasTagCode::AirSync_Commands:
                m_inCommands = false;
                break;
            case EasTagCode::AirSync_Responses:
                m_inResponses = false;
                break;
            case EasTagCode::AirSyncBase_Location:
                m_inLocation = false;
                break;
            case EasTagCode::AirSync_Add:
                if (m_inResponses) {
                    FinishResponse("Add", true);
                    m_inAdd = false;
                    break;
                }
                if (!m_currentServerId.empty()) {
                    FinalizeItem();
                    m_currentItem.putString("serverId", m_currentServerId.c_str());
                    m_cmd.m_serverAdds.push_back(BuildDbObject(m_currentItem));
                }
                m_inAdd = false;
                break;
            case EasTagCode::AirSync_Change:
                if (m_inResponses) {
                    FinishResponse("Change", false);
                    m_inChange = false;
                    break;
                }
                if (!m_currentServerId.empty()) {
                    FinalizeItem();
                    m_currentItem.putString("serverId", m_currentServerId.c_str());
                    m_cmd.m_serverChanges.push_back(BuildDbObject(m_currentItem));
                }
                m_inChange = false;
                break;
            case EasTagCode::AirSync_Delete:
                if (m_inResponses) {
                    FinishResponse("Delete", false);
                    m_inDelete = false;
                    break;
                }
                if (!m_currentServerId.empty()) {
                    m_cmd.m_serverDeletes.push_back(m_currentServerId);
                }
                m_inDelete = false;
                break;
            case EasTagCode::AirSync_ApplicationData:
                m_inApplicationData = false;
                break;
            case EasTagCode::AirSyncBase_Attachments:
                m_inAttachments = false;
                break;
            case EasTagCode::AirSyncBase_Attachment:
                m_currentAttachments.push_back(m_currentAttachment);
                m_inAttachment = false;
                break;

            // Calendar sub-structures: attach the completed container.
            case EasTagCode::Calendar_Recurrence:
                if (m_inRecurrence && !m_recurrence.empty()) {
                    m_currentItem.put("recurrence", m_recurrence);
                }
                m_inRecurrence = false;
                break;
            case EasTagCode::Calendar_Attendee:
                if (m_inAttendee && !m_attendee.empty()) {
                    m_attendees.push(m_attendee);
                }
                m_inAttendee = false;
                break;
            case EasTagCode::Calendar_Attendees:
                if (m_inAttendees && m_attendees.size() > 0) {
                    m_currentItem.put("attendees", m_attendees);
                }
                m_inAttendees = false;
                break;

            default:
                break;
        }
        m_currentTag = 0;
    }

    void Text(const std::string& text)
    {
        // <Responses> carries the server's verdict on each command we uploaded.
        // Its Status/ServerId are per item, so they must not reach the
        // collection-level state below.
        if (m_inResponses) {
            switch (m_currentTag) {
                case EasTagCode::AirSync_ClientId:
                    m_respClientId = text;
                    break;
                case EasTagCode::AirSync_ServerId:
                    m_respServerId = text;
                    break;
                case EasTagCode::AirSync_Status:
                    m_respStatus = atoi(text.c_str());
                    break;
                default:
                    break;
            }
            return;
        }

        // Sync-level Status (an error response like <Sync><Status>4</Status>
        // carries the status directly under Sync, outside any Collection).
        if (!m_inCollection && !m_inCommands &&
            m_currentTag == EasTagCode::AirSync_Status) {
            m_cmd.m_status = atoi(text.c_str());
            return;
        }

        // Collection-level properties
        if (m_inCollection && !m_inCommands) {
            switch (m_currentTag) {
                case EasTagCode::AirSync_Status:
                    m_cmd.m_status = atoi(text.c_str());
                    break;
                case EasTagCode::AirSync_SyncKey:
                    m_cmd.m_newSyncKey = text;
                    break;
                case EasTagCode::AirSync_CollectionId:
                    // Verify it matches our request
                    break;
                default:
                    break;
            }
        }

        // Item-level properties
        if (m_inCommands) {
            switch (m_currentTag) {
                case EasTagCode::AirSync_ServerId:
                    m_currentServerId = text;
                    break;
                default:
                    break;
            }
        }

        // ApplicationData properties (email fields, etc.)
        if (m_inApplicationData && (m_inAdd || m_inChange)) {
            if (m_inAttachment) {
                ParseAttachmentField(text);
            } else if (m_inLocation) {
                // 16.0+ sends the location as airsyncbase:Location/DisplayName
                // instead of calendar:Location.
                if (m_currentTag == EasTagCode::AirSyncBase_DisplayName && !text.empty()) {
                    m_currentItem.putString("location", text.c_str());
                }
            } else {
                ParseApplicationDataField(text);
            }
        }
    }

    void OpaqueData(const std::vector<unsigned char>& data)
    {
        (void)data;
    }

private:
    // One <Responses> entry is complete. An accepted Add tells us the ServerId
    // of the row we uploaded under ClientId; anything not Status 1 was refused.
    void FinishResponse(const char* command, bool isAdd)
    {
        if (m_respStatus == 1 || (m_respStatus == 0 && isAdd && !m_respServerId.empty())) {
            if (isAdd && !m_respClientId.empty() && !m_respServerId.empty()) {
                m_cmd.m_addResponses[m_respClientId] = m_respServerId;
            }
            return;
        }
        if (isAdd && m_respStatus == 7 && !m_respClientId.empty()) {
            m_cmd.m_addConflicts.push_back(m_respClientId);
            return;
        }
        MojLogError(SyncCommand::s_log,
                    "Server refused uploaded %s (clientId=%s serverId=%s): status %d",
                    command, m_respClientId.c_str(), m_respServerId.c_str(), m_respStatus);
    }

    // Clear the current item and all per-item sub-state at the start of an
    // Add/Change so nothing leaks from the previous item.
    void ResetItemState()
    {
        m_currentItem = MojObject();
        m_currentServerId.clear();
        m_currentAttachments.clear();
        m_recurrence = MojObject();
        m_attendees = MojObject();
        m_attendee = MojObject();
        m_categories = MojObject();
        m_inRecurrence = false;
        m_inAttendees = false;
        m_inAttendee = false;
    }

    // Attach accumulated sub-state that isn't bounded by its own container
    // element close. Categories arrive as repeated <Category> children of a
    // <Categories> element; Calendar and Tasks adapters both read "categories".
    void FinalizeItem()
    {
        if (m_categories.size() > 0) {
            m_currentItem.put("categories", m_categories);
        }
    }

    // Convert the raw EAS-field item (parsed straight off the wire with the key
    // names each adapter's ParseFromEas() expects) into a proper db8 object via
    // the adapter for this collection class, stamped with the folderId/accountId
    // every stored item needs. Unknown/unmapped classes (e.g. Notes) fall back
    // to the raw item so nothing is silently dropped, just not translated.
    MojObject BuildDbObject(const MojObject& rawItem)
    {
        MojObject dbObj;

        if (m_cmd.m_collectionClass == "Email") {
            EasEmailAdapter::ParseFromEas(rawItem, dbObj);
            dbObj.put("folderId", m_cmd.m_folderId);
            dbObj.put("accountId", m_cmd.GetClient().GetAccountId());
            // Write the body to a file and turn it into a "body" part (and drop
            // the transient inline body); the Email app renders from the file.
            WriteBodyPartToFile(dbObj, m_cmd.GetClient().GetAccountId(), m_cmd.m_folderId);
            // Append one part per attachment/inline image so the app can list them
            // and resolve cid: images (section carries the FileReference for download).
            AppendAttachmentParts(dbObj);
            return dbObj;
        }

        if (m_cmd.m_collectionClass == "Calendar") {
            EasEventAdapter::ParseFromEas(rawItem, dbObj);
        } else if (m_cmd.m_collectionClass == "Contacts") {
            EasContactAdapter::ParseFromEas(rawItem, dbObj);
        } else if (m_cmd.m_collectionClass == "Tasks") {
            EasTaskAdapter::ParseFromEas(rawItem, dbObj);
        } else {
            return rawItem;
        }

        dbObj.put("folderId", m_cmd.m_folderId);
        dbObj.put("accountId", m_cmd.GetClient().GetAccountId());
        return dbObj;
    }

    void ParseApplicationDataField(const std::string& text)
    {
        // Parse email/calendar/contact/task fields
        switch (m_currentTag) {
            // Email fields
            case EasTagCode::Email_Subject:
                m_currentItem.putString("subject", text.c_str());
                break;
            case EasTagCode::Email_From:
                m_currentItem.putString("from", text.c_str());
                break;
            case EasTagCode::Email_To:
                m_currentItem.putString("to", text.c_str());
                break;
            case EasTagCode::Email_CC:
                m_currentItem.putString("cc", text.c_str());
                break;
            case EasTagCode::Email_DateReceived:
                m_currentItem.putString("dateReceived", text.c_str());
                break;
            case EasTagCode::Email_Read:
                m_currentItem.putBool("read", text == "1");
                break;
            case EasTagCode::Email_Importance:
                m_currentItem.putInt("importance", atoi(text.c_str()));
                break;
            case EasTagCode::Email_MessageClass:
                m_currentItem.putString("messageClass", text.c_str());
                break;

            // Body content (AirSyncBase for protocol 12.0+)
            case EasTagCode::AirSyncBase_Data:
                m_currentItem.putString("body", text.c_str());
                break;
            case EasTagCode::AirSyncBase_Type:
                m_currentItem.putInt("bodyType", atoi(text.c_str()));
                break;
            case EasTagCode::AirSyncBase_EstimatedDataSize:
                m_currentItem.putInt("estimatedSize", atoi(text.c_str()));
                break;
            case EasTagCode::AirSyncBase_Truncated:
                m_currentItem.putBool("truncated", text == "1");
                break;

            // Legacy body (protocol < 12.0)
            case EasTagCode::Email_Body:
                m_currentItem.putString("body", text.c_str());
                break;

            // ================================================================
            // Calendar fields (code page 0x04). Keys match EasEventAdapter.
            // Recurrence/attendee sub-fields are routed into m_recurrence /
            // m_attendee, which the container EndElement attaches.
            // ================================================================
            case EasTagCode::Calendar_Subject:
                m_currentItem.putString("subject", text.c_str());
                break;
            case EasTagCode::Calendar_Location:
                m_currentItem.putString("location", text.c_str());
                break;
            case EasTagCode::Calendar_StartTime:
                m_currentItem.putString("startTime", text.c_str());
                break;
            case EasTagCode::Calendar_EndTime:
                m_currentItem.putString("endTime", text.c_str());
                break;
            case EasTagCode::Calendar_AllDayEvent:
                m_currentItem.putBool("allDayEvent", text != "0");
                break;
            case EasTagCode::Calendar_BusyStatus:
                m_currentItem.putInt("busyStatus", atoi(text.c_str()));
                break;
            case EasTagCode::Calendar_Sensitivity:
                m_currentItem.putInt("sensitivity", atoi(text.c_str()));
                break;
            case EasTagCode::Calendar_OrganizerEmail:
                m_currentItem.putString("organizerEmail", text.c_str());
                break;
            case EasTagCode::Calendar_OrganizerName:
                m_currentItem.putString("organizerName", text.c_str());
                break;
            case EasTagCode::Calendar_UID:
                m_currentItem.putString("uid", text.c_str());
                break;
            case EasTagCode::Calendar_Reminder:
                // 0 is a reminder at the start time, so text that is no number
                // must not pass for one.
                if (!text.empty() && text.find_first_not_of("0123456789") == std::string::npos) {
                    m_currentItem.putInt("reminder", atoi(text.c_str()));
                }
                break;
            case EasTagCode::Calendar_Category:
                m_categories.pushString(text.c_str());
                break;
            case EasTagCode::Calendar_Body:  // 2.5 legacy
                m_currentItem.putString("body", text.c_str());
                break;
            // Recurrence sub-fields (inside <Recurrence>)
            case EasTagCode::Calendar_RecurrenceType:
                m_recurrence.putInt("type", atoi(text.c_str()));
                break;
            case EasTagCode::Calendar_RecurrenceInterval:
                m_recurrence.putInt("interval", atoi(text.c_str()));
                break;
            case EasTagCode::Calendar_RecurrenceOccurrences:
                m_recurrence.putInt("occurrences", atoi(text.c_str()));
                break;
            case EasTagCode::Calendar_RecurrenceUntil:
                m_recurrence.putString("until", text.c_str());
                break;
            case EasTagCode::Calendar_RecurrenceDayOfWeek:
                m_recurrence.putInt("dayOfWeek", atoi(text.c_str()));
                break;
            case EasTagCode::Calendar_RecurrenceDayOfMonth:
                m_recurrence.putInt("dayOfMonth", atoi(text.c_str()));
                break;
            case EasTagCode::Calendar_RecurrenceMonthOfYear:
                m_recurrence.putInt("monthOfYear", atoi(text.c_str()));
                break;
            // Attendee sub-fields (inside <Attendees><Attendee>)
            case EasTagCode::Calendar_AttendeeEmail:
                m_attendee.putString("email", text.c_str());
                break;
            case EasTagCode::Calendar_AttendeeName:
                m_attendee.putString("name", text.c_str());
                break;
            case EasTagCode::Calendar_AttendeeStatus:
                m_attendee.putInt("attendeeStatus", atoi(text.c_str()));
                break;
            case EasTagCode::Calendar_AttendeeType:
                m_attendee.putInt("attendeeType", atoi(text.c_str()));
                break;

            // ================================================================
            // Contacts fields (code pages 0x01 / 0x0C). Keys match
            // EasContactAdapter.
            // ================================================================
            case EasTagCode::Contacts_FirstName:
                m_currentItem.putString("firstName", text.c_str());
                break;
            case EasTagCode::Contacts_LastName:
                m_currentItem.putString("lastName", text.c_str());
                break;
            case EasTagCode::Contacts_MiddleName:
                m_currentItem.putString("middleName", text.c_str());
                break;
            case EasTagCode::Contacts_Title:
                m_currentItem.putString("title", text.c_str());
                break;
            case EasTagCode::Contacts_Suffix:
                m_currentItem.putString("suffix", text.c_str());
                break;
            case EasTagCode::Contacts2_NickName:
                m_currentItem.putString("nickName", text.c_str());
                break;
            // Phone numbers
            case EasTagCode::Contacts_HomePhoneNumber:
                m_currentItem.putString("homePhoneNumber", text.c_str());
                break;
            case EasTagCode::Contacts_Home2PhoneNumber:
                m_currentItem.putString("home2PhoneNumber", text.c_str());
                break;
            case EasTagCode::Contacts_BusinessPhoneNumber:
                m_currentItem.putString("businessPhoneNumber", text.c_str());
                break;
            case EasTagCode::Contacts_Business2PhoneNumber:
                m_currentItem.putString("business2PhoneNumber", text.c_str());
                break;
            case EasTagCode::Contacts_MobilePhoneNumber:
                m_currentItem.putString("mobilePhoneNumber", text.c_str());
                break;
            case EasTagCode::Contacts_CarPhoneNumber:
                m_currentItem.putString("carPhoneNumber", text.c_str());
                break;
            case EasTagCode::Contacts_HomeFaxNumber:
                m_currentItem.putString("homeFaxNumber", text.c_str());
                break;
            case EasTagCode::Contacts_BusinessFaxNumber:
                m_currentItem.putString("businessFaxNumber", text.c_str());
                break;
            case EasTagCode::Contacts_PagerNumber:
                m_currentItem.putString("pagerNumber", text.c_str());
                break;
            case EasTagCode::Contacts_AssistantPhoneNumber:
                m_currentItem.putString("assistantPhoneNumber", text.c_str());
                break;
            case EasTagCode::Contacts_RadioPhoneNumber:
                m_currentItem.putString("radioPhoneNumber", text.c_str());
                break;
            case EasTagCode::Contacts2_CompanyMainPhone:
                m_currentItem.putString("companyMainPhone", text.c_str());
                break;
            // Emails
            case EasTagCode::Contacts_Email1Address:
                m_currentItem.putString("email1Address", text.c_str());
                break;
            case EasTagCode::Contacts_Email2Address:
                m_currentItem.putString("email2Address", text.c_str());
                break;
            case EasTagCode::Contacts_Email3Address:
                m_currentItem.putString("email3Address", text.c_str());
                break;
            // Home address
            case EasTagCode::Contacts_HomeStreet:
                m_currentItem.putString("homeAddressStreet", text.c_str());
                break;
            case EasTagCode::Contacts_HomeCity:
                m_currentItem.putString("homeAddressCity", text.c_str());
                break;
            case EasTagCode::Contacts_HomeState:
                m_currentItem.putString("homeAddressState", text.c_str());
                break;
            case EasTagCode::Contacts_HomePostalCode:
                m_currentItem.putString("homeAddressPostalCode", text.c_str());
                break;
            case EasTagCode::Contacts_HomeCountry:
                m_currentItem.putString("homeAddressCountry", text.c_str());
                break;
            // Business address
            case EasTagCode::Contacts_BusinessStreet:
                m_currentItem.putString("businessAddressStreet", text.c_str());
                break;
            case EasTagCode::Contacts_BusinessCity:
                m_currentItem.putString("businessAddressCity", text.c_str());
                break;
            case EasTagCode::Contacts_BusinessState:
                m_currentItem.putString("businessAddressState", text.c_str());
                break;
            case EasTagCode::Contacts_BusinessPostalCode:
                m_currentItem.putString("businessAddressPostalCode", text.c_str());
                break;
            case EasTagCode::Contacts_BusinessCountry:
                m_currentItem.putString("businessAddressCountry", text.c_str());
                break;
            // Organization
            case EasTagCode::Contacts_CompanyName:
                m_currentItem.putString("companyName", text.c_str());
                break;
            case EasTagCode::Contacts_Department:
                m_currentItem.putString("department", text.c_str());
                break;
            case EasTagCode::Contacts_JobTitle:
                m_currentItem.putString("jobTitle", text.c_str());
                break;
            case EasTagCode::Contacts_OfficeLocation:
                m_currentItem.putString("officeLocation", text.c_str());
                break;
            // Misc
            case EasTagCode::Contacts_Birthday:
                m_currentItem.putString("birthday", text.c_str());
                break;
            case EasTagCode::Contacts_Picture:
                m_currentItem.putString("picture", text.c_str());
                break;
            case EasTagCode::Contacts_Body:  // 2.5 legacy note body
                m_currentItem.putString("body", text.c_str());
                break;

            // ================================================================
            // Tasks fields (code page 0x09). Keys match EasTaskAdapter.
            // The UTC date variants are preferred (the adapter parses them as
            // UTC); the local variants are intentionally not mapped.
            // ================================================================
            case EasTagCode::Tasks_Subject:
                m_currentItem.putString("subject", text.c_str());
                break;
            case EasTagCode::Tasks_UtcDueDate:
                m_currentItem.putString("dueDate", text.c_str());
                break;
            case EasTagCode::Tasks_UtcStartDate:
                m_currentItem.putString("startDate", text.c_str());
                break;
            case EasTagCode::Tasks_DateCompleted:
                m_currentItem.putString("dateCompleted", text.c_str());
                break;
            case EasTagCode::Tasks_Importance:
                m_currentItem.putInt("importance", atoi(text.c_str()));
                break;
            case EasTagCode::Tasks_Complete:
                m_currentItem.putBool("complete", text != "0");
                break;
            case EasTagCode::Tasks_Sensitivity:
                m_currentItem.putInt("sensitivity", atoi(text.c_str()));
                break;
            case EasTagCode::Tasks_ReminderTime:
                m_currentItem.putString("reminderTime", text.c_str());
                break;
            case EasTagCode::Tasks_ReminderSet:
                m_currentItem.putBool("reminderSet", text != "0");
                break;
            case EasTagCode::Tasks_Category:
                m_categories.pushString(text.c_str());
                break;
            case EasTagCode::Tasks_Body:  // 2.5 legacy note body
                m_currentItem.putString("body", text.c_str());
                break;

            default:
                break;
        }
    }

    // Parse a field inside an <airsyncbase:Attachment>. Routed here (instead of
    // ParseApplicationDataField) while m_inAttachment is set, so attachment
    // ContentType/EstimatedDataSize do not overwrite the body's fields.
    void ParseAttachmentField(const std::string& text)
    {
        switch (m_currentTag) {
            case EasTagCode::AirSyncBase_FileReference:
                m_currentAttachment.fileRef = text;
                break;
            case EasTagCode::AirSyncBase_ContentId:
                m_currentAttachment.contentId = text;
                break;
            case EasTagCode::AirSyncBase_ContentType:
                m_currentAttachment.mimeType = text;
                break;
            case EasTagCode::AirSyncBase_DisplayName:
                m_currentAttachment.displayName = text;
                break;
            case EasTagCode::AirSyncBase_IsInline:
                m_currentAttachment.isInline = (text == "1");
                break;
            case EasTagCode::AirSyncBase_Method:
                m_currentAttachment.method = atoi(text.c_str());
                break;
            case EasTagCode::AirSyncBase_EstimatedDataSize:
                m_currentAttachment.estimatedSize = atoi(text.c_str());
                break;
            default:
                break;
        }
    }

    // Append one email "part" per collected attachment to dbObj.parts, alongside
    // the body part WriteBodyPartToFile() already added. The partId (_id) is
    // <serverId>_<index> so the Email app can map its downloadAttachment partId
    // back to a part; "section" carries the EAS FileReference used to fetch it.
    void AppendAttachmentParts(MojObject& dbObj)
    {
        if (m_currentAttachments.empty()) {
            return;
        }

        MojObject parts;
        dbObj.get("parts", parts);  // body part, if any (2-arg bool get)

        for (size_t i = 0; i < m_currentAttachments.size(); ++i) {
            const AttachmentInfo& att = m_currentAttachments[i];

            char idbuf[96];
            snprintf(idbuf, sizeof(idbuf), "%s_%zu", m_currentServerId.c_str(), i);

            MojObject part;
            part.putString("_id", idbuf);
            part.putString("type", att.isInline ? "inline" : "attachment");
            if (!att.contentId.empty()) {
                part.putString("contentId", att.contentId.c_str());
            }
            part.putString("mimeType",
                           att.mimeType.empty() ? "application/octet-stream"
                                                : att.mimeType.c_str());
            if (!att.displayName.empty()) {
                part.putString("name", att.displayName.c_str());
            }
            part.putInt("estimatedSize", att.estimatedSize);
            part.putString("section", att.fileRef.c_str());
            part.putString("path", "");

            parts.push(part);
        }

        dbObj.put("parts", parts);
    }

    SyncCommand&            m_cmd;
    bool                    m_inCollection;
    bool                    m_inCommands;
    bool                    m_inResponses;   // <Responses>: verdicts on our uploads
    bool                    m_inAdd;
    bool                    m_inChange;
    bool                    m_inDelete;
    bool                    m_inApplicationData;
    bool                    m_inAttachments;
    bool                    m_inAttachment;
    bool                    m_inRecurrence;
    bool                    m_inAttendees;
    bool                    m_inAttendee;
    bool                    m_inLocation;    // airsyncbase:Location (16.0+)
    int                     m_respStatus;    // current <Responses> entry
    EasTagCode::EasTag      m_currentTag;
    std::string             m_respClientId;
    std::string             m_respServerId;

    // Current item being parsed
    MojObject               m_currentItem;
    std::string             m_currentServerId;

    // Attachments (airsyncbase:Attachments) collected for the current item.
    // BuildDbObject() turns these into email "parts".
    AttachmentInfo              m_currentAttachment;
    std::vector<AttachmentInfo> m_currentAttachments;

    // Sub-structures accumulated while parsing a Calendar item (attached to
    // m_currentItem when their container element closes). m_categories is used
    // by Calendar and Tasks items.
    MojObject               m_recurrence;
    MojObject               m_attendees;
    MojObject               m_attendee;
    MojObject               m_categories;
};

SyncCommand::SyncCommand(EasClient& client, const MojObject& folderId)
    : EasNetworkCommand(client, EasCommandType::Sync)
    , m_folderId(folderId)
    , m_filterType(Filter_3Days)
    , m_bodyType(Body_HTML)
    , m_truncationSize(32768)
    , m_windowSize(25)
    , m_getChanges(true)
    , m_status(0)
    , m_moreAvailable(false)
    , m_uploadBatch(kUploadBatch)
    , m_uploadsSkipped(0)
    , m_localChangesGathered(false)
    , m_upsyncEnabled(false)
    , m_upsyncWatermark(0)
    , m_maxGatheredRev(0)
    , m_maxStoredRev(0)
    , m_isDefaultFolder(false)
    , m_upsyncEligible(false)
    , m_folderInfoLoaded(false)
    , m_supportedStored(false)
    , m_sentSupported(false)
    , m_completeDeferred(false)
    , m_finished(false)
    , m_uploadUnacknowledged(false)
    , m_gatherFailed(false)
    , m_scopeOnly(false)
    , m_writesPending(0)
    , m_waitingForWrites(false)
    , m_newWatermark(0)
    , m_otherChangeRev(0)
    , m_otherChangedIds(MojObject::TypeArray)
    , m_otherDeletedServerIds(MojObject::TypeArray)
    , m_taskListResolved(false)
    , m_calendarResolved(false)
    , m_existingIdsResolved(false)
    , m_existingIdsComplete(false)
    , m_putItemsSlot(this, &SyncCommand::PutItemsResponse)
    , m_mergeItemsSlot(this, &SyncCommand::MergeItemsResponse)
    , m_deleteItemsSlot(this, &SyncCommand::DeleteItemsResponse)
    , m_getTaskListSlot(this, &SyncCommand::GetTaskListResponse)
    , m_createTaskListSlot(this, &SyncCommand::CreateTaskListResponse)
    , m_getCalendarSlot(this, &SyncCommand::GetCalendarResponse)
    , m_createCalendarSlot(this, &SyncCommand::CreateCalendarResponse)
    , m_updateFolderSyncKeySlot(this, &SyncCommand::UpdateFolderSyncKeyResponse)
    , m_getExistingIdsSlot(this, &SyncCommand::GetExistingIdsResponse)
    , m_getWatermarkSlot(this, &SyncCommand::GetWatermarkResponse)
    , m_getScopeSlot(this, &SyncCommand::GetScopeResponse)
    , m_getMaxDeletedRevSlot(this, &SyncCommand::GetMaxDeletedRevResponse)
    , m_failAfterWriteSlot(this, &SyncCommand::FailAfterWriteResponse)
    , m_getLocalChangesSlot(this, &SyncCommand::GatherLocalChangesResponse)
    , m_stampServerIdsSlot(this, &SyncCommand::StampServerIdsResponse)
    , m_dropResentAddsSlot(this, &SyncCommand::StampServerIdsResponse)
    , m_getMaxUpsyncRevSlot(this, &SyncCommand::GetMaxUpsyncRevResponse)
    , m_updateUpsyncRevSlot(this, &SyncCommand::UpdateFolderUpsyncRevResponse)
    , m_scanSlot(this, &SyncCommand::ScanForOtherChangesResponse)
    , m_getPendingRowsSlot(this, &SyncCommand::GetPendingRowsResponse)
{
    // (slots declared last in the header, initialized last here too — matches
    // declaration order, avoids a -Wreorder warning)
}

SyncCommand::~SyncCommand()
{
}

void SyncCommand::Run()
{
    MojLogInfo(s_log, "Running Sync command for folder: %s", m_folderServerId.c_str());
    m_running = true;

    // Clear previous results
    m_serverAdds.clear();
    m_serverChanges.clear();
    m_serverDeletes.clear();
    m_moreAvailable = false;
    m_newSyncKey.clear();
    m_addResponses.clear();
    m_addConflicts.clear();

    // A PIM command first reads its folder record, and gathers the local
    // changes for the first request it sends with a real sync key: the first
    // request, or the one after a SyncKey 0 priming (the server takes no client
    // commands with SyncKey 0, and nothing has been written from the server at
    // that point, so the gather still sees local changes only). Both steps are
    // asynchronous; the request is built once they complete.
    if (m_localChangesGathered) {
        m_localAdds.clear();
        m_localChanges.clear();
        m_localDeletes.clear();
    } else if (IsPimUpsyncClass()) {
        if (!m_folderInfoLoaded) {
            m_folderInfoLoaded = true;
            GatherLocalChanges();
            return;
        }
        if (!m_syncKey.empty() && m_syncKey != "0") {
            GatherOrSend();
            return;
        }
    }

    BuildAndSendRequest();
}

void SyncCommand::BuildAndSendRequest()
{
    // Generate WBXML request
    WbxmlEncoder encoder;
    GenerateSyncRequest(encoder);

    // Send request
    SendRequest(encoder.GetWbxml());
}

bool SyncCommand::IsPimUpsyncClass() const
{
    return m_collectionClass == "Calendar" || m_collectionClass == "Contacts" ||
           m_collectionClass == "Tasks";
}

bool SyncCommand::NeedsSupported() const
{
    return m_upsyncEligible && m_collectionClass == "Contacts";
}

const MojChar* SyncCommand::UpsyncRevProp() const
{
    // com.palm.task.eas:1 comes from core-apps and names its revSet "syncRev".
    return m_collectionClass == "Tasks" ? _T("syncRev") : _T("upsyncRev");
}

bool SyncCommand::UpsyncScope(const MojChar*& propOut, MojObject& valueOut) const
{
    if (m_collectionClass == "Calendar") {
        propOut = _T("calendarId");
        valueOut = m_calendarId;
    } else if (m_collectionClass == "Tasks") {
        propOut = _T("taskListId");
        valueOut = m_taskListId;
    } else if (m_collectionClass == "Contacts") {
        propOut = _T("accountId");
        valueOut = m_client.GetAccountId();
    } else {
        return false;
    }
    return !valueOut.undefined();
}

void SyncCommand::GatherLocalChanges()
{
    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    MojErr err = MojErrNotFound;
    if (db) {
        err = db->GetFolderById(m_getWatermarkSlot, m_folderId);
    }
    if (err != MojErrNone) {
        MojLogError(s_log, "Upsync: could not read folder record (%d); syncing without local changes",
                    (int)err);
        BuildAndSendRequest();
    }
}

MojErr SyncCommand::GetWatermarkResponse(MojObject& response, MojErr errCode)
{
    m_upsyncEnabled = false;
    m_upsyncEligible = false;
    bool supportedSent = false;

    if (errCode != MojErrNone) {
        MojLogError(s_log, "Upsync: folder read failed: %d", (int)errCode);
    } else {
        MojObject results;
        MojObject folder;
        if (response.get("results", results) && results.size() > 0 && results.at(0, folder)) {
            // FolderSync types: 7/8/9 are the default Tasks/Calendar/Contacts
            // folders, 13/14/15 user-created ones. Anything else in these classes
            // (e.g. 19, the recipient-information cache) is never uploaded to.
            MojInt64 type = 0;
            if (folder.get("type", type)) {
                m_isDefaultFolder = (type == 7 || type == 8 || type == 9);
                m_upsyncEligible = m_isDefaultFolder || type == 13 || type == 14 || type == 15;
            }

            MojInt64 rev = 0;
            if (m_upsyncEligible && folder.get("lastUpsyncRev", rev)) {
                m_upsyncWatermark = rev;
                m_upsyncEnabled = true;
            }
            folder.get("supportedSent", supportedSent);

            // Changes the sync before this one could not put above the watermark.
            MojObject list;
            if (m_upsyncEnabled && folder.get("upsyncPendingIds", list)) {
                for (MojObject::ConstArrayIterator it = list.arrayBegin(); it != list.arrayEnd(); ++it) {
                    m_pendingIds.push_back(*it);
                }
            }
            if (m_upsyncEnabled && folder.get("upsyncPendingDeletes", list)) {
                for (MojObject::ConstArrayIterator it = list.arrayBegin(); it != list.arrayEnd(); ++it) {
                    MojString serverId;
                    if (it->stringValue(serverId) == MojErrNone && !serverId.empty()) {
                        m_pendingDeleteServerIds.push_back(std::string(serverId.data()));
                    }
                }
            }
        }
    }

    m_supportedStored = supportedSent;

    if (m_syncKey.empty() || m_syncKey == "0") {
        // Priming request: the server takes no client commands with SyncKey 0.
        // Run() gathers before the request that follows it.
        BuildAndSendRequest();
        return MojErrNone;
    }

    GatherOrSend();
    return MojErrNone;
}

void SyncCommand::GatherOrSend()
{
    if (NeedsSupported() && !m_supportedStored && !m_sentSupported) {
        // This collection was primed before we sent <Supported>, so the server
        // would delete every property a <Change> of ours leaves out. Prime it
        // again (SyncKey 0, now with the list); the items come back as Adds and
        // are merged onto the existing rows by serverId. Run() comes back here
        // for the request after the priming.
        MojLogInfo(s_log, "Upsync: re-priming %s with <Supported>", m_folderServerId.c_str());
        m_syncKey = "0";
        BuildAndSendRequest();
        return;
    }

    m_localChangesGathered = true;

    if (!m_upsyncEnabled && !m_upsyncEligible) {
        BuildAndSendRequest();      // not an upload folder
        return;
    }

    // Without a watermark nothing is gathered: this sync establishes it and
    // local changes upload from the next one. The container is looked up all
    // the same, so that the end of the sync can tell which of the rows under
    // it were made here (see ScanForOtherChanges).
    m_scopeOnly = !m_upsyncEnabled;
    ResolveScopeAndGather();
}

void SyncCommand::ResolveScopeAndGather()
{
    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    if (!db) {
        BuildAndSendRequest();
        return;
    }

    MojErr err = MojErrNone;
    if (m_collectionClass == "Calendar" && m_calendarId.undefined()) {
        if (GetClient().HasCachedCalendarId()) {
            m_calendarId = GetClient().CachedCalendarId();
            m_calendarResolved = true;
        } else {
            err = db->GetCalendar(m_getScopeSlot, GetClient().GetAccountId());
            if (err == MojErrNone) {
                return;  // resume in GetScopeResponse()
            }
        }
    } else if (m_collectionClass == "Tasks" && m_taskListId.undefined()) {
        err = db->GetTaskList(m_getScopeSlot, GetClient().GetAccountId());
        if (err == MojErrNone) {
            return;  // resume in GetScopeResponse()
        }
    }

    if (err != MojErrNone) {
        MojLogError(s_log, "Upsync: container lookup failed to issue: %d", (int)err);
        m_gatherFailed = true;
        BuildAndSendRequest();
        return;
    }
    StartLocalChangesQuery();
}

MojErr SyncCommand::GetScopeResponse(MojObject& response, MojErr errCode)
{
    MojObject results;
    MojObject first;
    MojObject id;
    if (errCode == MojErrNone && response.get("results", results) && results.size() > 0 &&
        results.at(0, first) && first.get("_id", id)) {
        if (m_collectionClass == "Calendar") {
            m_calendarId = id;
            m_calendarResolved = true;
            GetClient().SetCachedCalendarId(id);
        } else {
            m_taskListId = id;
            m_taskListResolved = true;
        }
        StartLocalChangesQuery();
    } else {
        // No calendar / task list record yet, so no app can have filed a row
        // under one. SaveItemsToDatabase() creates it when the first item lands.
        // A lookup that failed says nothing about rows: see m_gatherFailed.
        if (errCode != MojErrNone) {
            MojLogError(s_log, "Upsync: container lookup failed: %d", (int)errCode);
            m_gatherFailed = true;
        }
        BuildAndSendRequest();
    }
    return MojErrNone;
}

void SyncCommand::StartLocalChangesQuery()
{
    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    const MojChar* kind = CollectionKind();
    const MojChar* scopeProp = NULL;
    MojObject scopeValue;
    if (m_scopeOnly || !db || !kind || !UpsyncScope(scopeProp, scopeValue)) {
        BuildAndSendRequest();
        return;
    }

    // May be called from this slot's own handler (next page).
    m_getLocalChangesSlot.cancel();
    MojErr err = db->GetLocalChanges(m_getLocalChangesSlot, kind, scopeProp, scopeValue,
                                     UpsyncRevProp(), m_upsyncWatermark, m_localChangesPage);
    if (err != MojErrNone) {
        MojLogError(s_log, "Upsync: GetLocalChanges failed to issue: %d", (int)err);
        m_localAdds.clear();
        m_localChanges.clear();
        m_localDeletes.clear();
        m_clientIdToId.clear();
        m_ownRevs.clear();
        m_gatherFailed = true;
        BuildAndSendRequest();
    }
}

MojErr SyncCommand::GatherLocalChangesResponse(MojObject& response, MojErr errCode)
{
    if (errCode != MojErrNone) {
        // Non-fatal: sync down as before; the rows stay above the watermark only
        // if nothing was gathered, so do not half-upload.
        MojLogError(s_log, "Upsync: GetLocalChanges failed: %d", (int)errCode);
        m_localAdds.clear();
        m_localChanges.clear();
        m_localDeletes.clear();
        m_clientIdToId.clear();
        m_upsyncEnabled = false;
        m_gatherFailed = true;
        BuildAndSendRequest();
        return MojErrNone;
    }

    MojObject results;
    if (response.get("results", results)) {
        for (MojObject::ConstArrayIterator it = results.arrayBegin();
             it != results.arrayEnd(); ++it) {
            TakeLocalRow(*it);
        }
    }

    if (DatabaseAdapter::GetNextPage(response, m_localChangesPage)) {
        StartLocalChangesQuery();   // resumes here, or builds the request on failure
        return MojErrNone;
    }

    // Then the rows the folder record lists as still to be uploaded.
    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    const MojChar* kind = CollectionKind();
    if (db && kind && !m_pendingIds.empty()) {
        MojErr err = db->GetItemsByIds(m_getPendingRowsSlot, kind, m_pendingIds);
        if (err == MojErrNone) {
            return MojErrNone;
        }
        MojLogError(s_log, "Upsync: reading the pending rows failed to issue: %d", (int)err);
        return GetPendingRowsResponse(response, err);
    }
    FinishGather();
    return MojErrNone;
}

MojErr SyncCommand::GetPendingRowsResponse(MojObject& response, MojErr errCode)
{
    if (errCode != MojErrNone) {
        // As for the gather itself: upload nothing, and keep watermark and list.
        MojLogError(s_log, "Upsync: reading the pending rows failed: %d", (int)errCode);
        m_localAdds.clear();
        m_localChanges.clear();
        m_localDeletes.clear();
        m_clientIdToId.clear();
        m_ownRevs.clear();
        m_upsyncEnabled = false;
        m_gatherFailed = true;
        BuildAndSendRequest();
        return MojErrNone;
    }
    MojObject results;
    if (response.get("results", results)) {
        for (MojObject::ConstArrayIterator it = results.arrayBegin();
             it != results.arrayEnd(); ++it) {
            TakeLocalRow(*it);
        }
    }
    FinishGather();
    return MojErrNone;
}

void SyncCommand::FinishGather()
{
    for (size_t i = 0; i < m_pendingDeleteServerIds.size(); ++i) {
        bool listed = false;
        for (size_t j = 0; !listed && j < m_localDeletes.size(); ++j) {
            MojString serverId;
            bool found = false;
            listed = m_localDeletes[j].get("serverId", serverId, found) == MojErrNone && found &&
                     m_pendingDeleteServerIds[i] == serverId.data();
        }
        if (!listed) {
            MojObject entry;
            entry.putString("serverId", m_pendingDeleteServerIds[i].c_str());
            m_localDeletes.push_back(entry);
        }
    }

    MojLogInfo(s_log, "Upsync %s: %zu adds, %zu changes, %zu deletes to upload (watermark %lld)",
               m_collectionClass.c_str(), m_localAdds.size(), m_localChanges.size(),
               m_localDeletes.size(), (long long)m_upsyncWatermark);
    m_pendingAdds.swap(m_localAdds);
    m_pendingChanges.swap(m_localChanges);
    m_pendingDeletes.swap(m_localDeletes);
    TakeUploadSlice();
    BuildAndSendRequest();
}

void SyncCommand::TakeLocalRow(const MojObject& row)
{
    MojObject id;
    if (!row.get("_id", id)) {
        return;
    }

    MojInt64 rev = 0;
    if (row.get(UpsyncRevProp(), rev) && rev > m_maxGatheredRev) {
        m_maxGatheredRev = rev;
    }

    // The container can hold rows of more than one server folder. A row
    // already tied to another folder is that folder's to upload; a row an
    // app just created has no folder yet and goes to the default one.
    MojObject rowFolder;
    const bool hasFolder = row.get("folderId", rowFolder) && !rowFolder.undefined() &&
                           !rowFolder.null();
    if (hasFolder ? (rowFolder != m_folderId) : !m_isDefaultFolder) {
        return;
    }

    MojString idText;
    if (id.stringValue(idText) == MojErrNone && !m_gatheredIds.insert(std::string(idText.data())).second) {
        return;     // listed as pending and changed again since
    }

    bool deleted = false;
    row.get("_del", deleted);

    MojString serverId;
    bool haveServerId = false;
    if (row.get("serverId", serverId, haveServerId) != MojErrNone || serverId.empty()) {
        haveServerId = false;
    }

    // This is the state that gets uploaded. A row that has another
    // revision when the sync ends was edited meanwhile.
    if (rev > 0) {
        m_ownRevs.insert(rev);
    }

    MojObject entry;
    if (deleted) {
        if (!haveServerId) {
            return;  // created and deleted here; the server never saw it
        }
        entry.putString("serverId", serverId.data());
        m_localDeletes.push_back(entry);
    } else if (haveServerId) {
        entry.putString("serverId", serverId.data());
        entry.put("dbObj", row);
        m_localChanges.push_back(entry);
    } else {
        // The row's _id doubles as the ClientId: unique, and the same on
        // a retry of the same Add.
        MojString clientId;
        if (id.stringValue(clientId) != MojErrNone || clientId.empty()) {
            return;
        }
        entry.putString("clientId", clientId.data());
        entry.put("dbObj", row);
        m_localAdds.push_back(entry);
        m_clientIdToId[std::string(clientId.data())] = id;
    }
}

namespace {

// Move up to room items from the front of from to the back of to.
void MoveFront(std::vector<MojObject>& from, std::vector<MojObject>& to, size_t& room)
{
    const size_t n = from.size() < room ? from.size() : room;
    to.insert(to.end(), from.begin(), from.begin() + static_cast<std::ptrdiff_t>(n));
    from.erase(from.begin(), from.begin() + static_cast<std::ptrdiff_t>(n));
    room -= n;
}

}  // namespace

// The next part of the gathered changes for one request. Exchange Online
// refuses a Sync that carries a few hundred commands (Status 4, seen with 250),
// so they go out a batch at a time, each request with the key of the reply
// before it.
void SyncCommand::TakeUploadSlice()
{
    m_localAdds.clear();
    m_localChanges.clear();
    m_localDeletes.clear();
    size_t room = m_uploadBatch;
    MoveFront(m_pendingAdds, m_localAdds, room);
    MoveFront(m_pendingChanges, m_localChanges, room);
    MoveFront(m_pendingDeletes, m_localDeletes, room);
}

// Another request of the same command: what Run() resets, without the gather.
void SyncCommand::SendNextUploadRequest()
{
    m_serverAdds.clear();
    m_serverChanges.clear();
    m_serverDeletes.clear();
    m_moreAvailable = false;
    m_newSyncKey.clear();
    m_addResponses.clear();
    m_addConflicts.clear();
    m_status = 0;
    // The writes of the reply before this one have been answered (see
    // AfterWrites); this only guards against connecting a slot twice.
    m_putItemsSlot.cancel();
    m_mergeItemsSlot.cancel();
    m_deleteItemsSlot.cancel();
    m_updateFolderSyncKeySlot.cancel();
    m_writesPending = 0;
    m_waitingForWrites = false;
    BuildAndSendRequest();
}

// After a reply has been stored: send the next batch if there is one.
bool SyncCommand::ContinueUpload()
{
    if (!m_completeDeferred || m_uploadUnacknowledged) {
        return false;
    }
    if (m_pendingAdds.empty() && m_pendingChanges.empty() && m_pendingDeletes.empty()) {
        return false;
    }
    // A batch went through: back towards the full size after a refusal.
    m_uploadBatch = (m_uploadBatch * 2 < kUploadBatch) ? m_uploadBatch * 2 : kUploadBatch;
    TakeUploadSlice();
    MojLogInfo(s_log, "Upsync %s: sending the next %zu changes (%zu left after them)",
               m_collectionClass.c_str(),
               m_localAdds.size() + m_localChanges.size() + m_localDeletes.size(),
               m_pendingAdds.size() + m_pendingChanges.size() + m_pendingDeletes.size());
    SendNextUploadRequest();
    return true;
}

// The server refused a whole request (Status 4 or 6) that carried changes of
// ours. It does not say which one it objects to, or whether there were just
// too many, so the same changes go again in batches half the size. A change
// refused on its own is left out, and the watermark passes it at the end so
// the folder keeps syncing.
bool SyncCommand::RetryRefusedUpload()
{
    const size_t sent = m_localAdds.size() + m_localChanges.size() + m_localDeletes.size();
    if (sent == 0) {
        return false;
    }
    if (sent > 1) {
        MojLogWarning(s_log, "Upsync %s: server refused a request carrying %zu changes; "
                      "sending them again in smaller batches", m_collectionClass.c_str(), sent);
        m_pendingAdds.insert(m_pendingAdds.begin(), m_localAdds.begin(), m_localAdds.end());
        m_pendingChanges.insert(m_pendingChanges.begin(), m_localChanges.begin(), m_localChanges.end());
        m_pendingDeletes.insert(m_pendingDeletes.begin(), m_localDeletes.begin(), m_localDeletes.end());
        m_uploadBatch = sent / 2;
    } else {
        const MojObject& entry = !m_localAdds.empty() ? m_localAdds[0]
                               : !m_localChanges.empty() ? m_localChanges[0] : m_localDeletes[0];
        MojString id;
        bool found = false;
        if (entry.get("clientId", id, found) != MojErrNone || !found) {
            (void)entry.get("serverId", id, found);
        }
        ++m_uploadsSkipped;
        MojLogError(s_log, "Upsync %s: server refused the %s of %s on its own; not uploaded",
                    m_collectionClass.c_str(),
                    !m_localAdds.empty() ? "Add" : !m_localChanges.empty() ? "Change" : "Delete",
                    id.data());
    }
    // With nothing left this is a plain request, which ends the sync the usual
    // way, watermark included.
    TakeUploadSlice();
    SendNextUploadRequest();
    return true;
}

void SyncCommand::GenerateSyncRequest(WbxmlEncoder& encoder)
{
    MojLogInfo(s_log, "Generating Sync request, syncKey=%s", m_syncKey.c_str());

    // <Sync>
    //   <Collections>
    //     <Collection>
    //       <Class>Email</Class>
    //       <SyncKey>0</SyncKey>
    //       <CollectionId>5</CollectionId>
    //       <DeletesAsMoves>1</DeletesAsMoves>
    //       <GetChanges>1</GetChanges>
    //       <WindowSize>25</WindowSize>
    //       <Options>
    //         <FilterType>2</FilterType>
    //         <BodyPreference>
    //           <Type>1</Type>
    //           <TruncationSize>32768</TruncationSize>
    //         </BodyPreference>
    //       </Options>
    //     </Collection>
    //   </Collections>
    // </Sync>

    encoder.StartTag(EasTagCode::AirSync_Sync);
    encoder.StartTag(EasTagCode::AirSync_Collections);

    GenerateCollectionRequest(encoder);

    encoder.EndTag(EasTagCode::AirSync_Collections);
    encoder.EndTag(EasTagCode::AirSync_Sync);
}

void SyncCommand::GenerateCollectionRequest(WbxmlEncoder& encoder)
{
    encoder.StartTag(EasTagCode::AirSync_Collection);

    // NOTE: the airsync:Class element is NOT sent in Sync requests for protocol
    // 14.0+ (the server derives the class from CollectionId). Sending it makes
    // Exchange 16.1 reject the request with Sync Status 4 (protocol error), so
    // it is intentionally omitted.

    // Sync key (use "0" for initial sync)
    std::string syncKey = m_syncKey.empty() ? "0" : m_syncKey;
    encoder.Text(EasTagCode::AirSync_SyncKey, syncKey);

    // Collection ID (folder server ID)
    encoder.Text(EasTagCode::AirSync_CollectionId, m_folderServerId);

    // <Supported> is only valid on the priming request, right after CollectionId.
    if ((m_syncKey.empty() || m_syncKey == "0") && NeedsSupported()) {
        EasContactAdapter::EncodeSupported(encoder);
        m_sentSupported = true;
    }

    // Only include these options for non-initial sync
    if (m_syncKey != "0" && !m_syncKey.empty()) {
        // DeletesAsMoves - move deleted items to trash
        // encoder.TextInt(EasTagCode::AirSync_DeletesAsMoves, 1);

        // GetChanges
        if (m_getChanges) {
            encoder.TextInt(EasTagCode::AirSync_GetChanges, 1);
        }

        // WindowSize - max items per response
        encoder.TextInt(EasTagCode::AirSync_WindowSize, m_windowSize);

        // Generate options
        GenerateOptions(encoder);

        // Generate local changes to upload
        GenerateLocalChanges(encoder);
    }

    encoder.EndTag(EasTagCode::AirSync_Collection);
}

void SyncCommand::GenerateOptions(WbxmlEncoder& encoder)
{
    encoder.StartTag(EasTagCode::AirSync_Options);

    // Filter type (how much history to sync). The set of valid FilterType values
    // is class-specific in EAS; sending one that is invalid for the collection's
    // class makes Exchange reject the whole Sync with Status 4 (protocol error):
    //   - Email:                 0-5 all valid
    //   - Calendar:              only 0,4,5,6,7 (the day-granularity 1,2,3 are
    //                            rejected). Future events sync regardless of the
    //                            filter, so mapping an invalid value to "all" is
    //                            safe.
    //   - Contacts/Tasks/Notes:  filtering is unsupported; ANY non-zero FilterType
    //                            is rejected.
    // Compute an effective filter that is legal for this collection's class.
    FilterType effFilter = m_filterType;
    if (m_collectionClass == "Contacts" || m_collectionClass == "Tasks" ||
        m_collectionClass == "Notes") {
        effFilter = Filter_All;
    } else if (m_collectionClass == "Calendar") {
        if (effFilter == Filter_1Day || effFilter == Filter_3Days ||
            effFilter == Filter_1Week) {
            effFilter = Filter_All;
        }
    }

    if (effFilter != Filter_All) {
        encoder.TextInt(EasTagCode::AirSync_FilterType, static_cast<int>(effFilter));
    }

    // What the user changed here goes before a change the server holds for the
    // same item. The server's default is the other way round, and Exchange has
    // such a change waiting for every event we add (it fills in the UID and the
    // organizer): an edit made right after creating an event came back
    // refused with Status 7 and was overwritten by the server's copy.
    if (!m_localAdds.empty() || !m_localChanges.empty() || !m_localDeletes.empty()) {
        encoder.TextInt(EasTagCode::AirSync_Conflict, 0);
    }

    // Body preference (protocol 12.0+). Notes of events, contacts and tasks are
    // plain text in the apps and are uploaded as plain text, so ask for them
    // that way; HTML would show up as markup and be sent back as such.
    encoder.StartTag(EasTagCode::AirSyncBase_BodyPreference);
    encoder.TextInt(EasTagCode::AirSyncBase_Type,
                    IsPimUpsyncClass() ? 1 : static_cast<int>(m_bodyType));
    encoder.TextInt(EasTagCode::AirSyncBase_TruncationSize, m_truncationSize);
    encoder.EndTag(EasTagCode::AirSyncBase_BodyPreference);

    encoder.EndTag(EasTagCode::AirSync_Options);
}

void SyncCommand::EncodeApplicationData(const MojObject& dbObj, WbxmlEncoder& encoder, bool isAdd)
{
    if (m_collectionClass == "Calendar") {
        EasEventAdapter::EncodeToWbxml(dbObj, encoder,
                                       strtod(GetClient().GetProtocolVersion().c_str(), NULL), isAdd);
    } else if (m_collectionClass == "Contacts") {
        EasContactAdapter::EncodeToWbxml(dbObj, encoder);
    } else if (m_collectionClass == "Tasks") {
        EasTaskAdapter::EncodeToWbxml(dbObj, encoder);
    }
}

void SyncCommand::GenerateLocalChanges(WbxmlEncoder& encoder)
{
    // Skip if no local changes
    if (m_localAdds.empty() && m_localChanges.empty() && m_localDeletes.empty()) {
        return;
    }

    encoder.StartTag(EasTagCode::AirSync_Commands);

    // Add new items
    for (size_t i = 0; i < m_localAdds.size(); ++i) {
        MojString clientId;
        bool found = false;
        MojObject dbObj;
        if (m_localAdds[i].get("clientId", clientId, found) != MojErrNone || !found ||
            !m_localAdds[i].get("dbObj", dbObj)) {
            continue;
        }

        encoder.StartTag(EasTagCode::AirSync_Add);
        // ClientId - how the <Responses> entry is matched back to the row
        encoder.Text(EasTagCode::AirSync_ClientId, clientId.data());
        encoder.StartTag(EasTagCode::AirSync_ApplicationData);
        EncodeApplicationData(dbObj, encoder, true);
        encoder.EndTag(EasTagCode::AirSync_ApplicationData);
        encoder.EndTag(EasTagCode::AirSync_Add);
    }

    // Change existing items
    for (size_t i = 0; i < m_localChanges.size(); ++i) {
        MojString serverId;
        bool found = false;
        MojObject dbObj;
        if (m_localChanges[i].get("serverId", serverId, found) != MojErrNone || !found ||
            !m_localChanges[i].get("dbObj", dbObj)) {
            continue;
        }

        encoder.StartTag(EasTagCode::AirSync_Change);
        encoder.Text(EasTagCode::AirSync_ServerId, serverId.data());
        encoder.StartTag(EasTagCode::AirSync_ApplicationData);
        EncodeApplicationData(dbObj, encoder, false);
        encoder.EndTag(EasTagCode::AirSync_ApplicationData);
        encoder.EndTag(EasTagCode::AirSync_Change);
    }

    // Delete items
    for (size_t i = 0; i < m_localDeletes.size(); ++i) {
        MojString serverId;
        bool found = false;
        if (m_localDeletes[i].get("serverId", serverId, found) != MojErrNone || !found) {
            continue;
        }

        encoder.StartTag(EasTagCode::AirSync_Delete);
        encoder.Text(EasTagCode::AirSync_ServerId, serverId.data());
        encoder.EndTag(EasTagCode::AirSync_Delete);
    }

    encoder.EndTag(EasTagCode::AirSync_Commands);
}

void SyncCommand::HandleHttpResponse(int statusCode,
                                     const std::vector<unsigned char>& body)
{
    MojLogInfo(s_log, "Sync HTTP response for folder %s: %d, body size: %zu",
               m_folderServerId.c_str(), statusCode, body.size());
    if (statusCode != 200) {
        char msg[64];
        snprintf(msg, sizeof(msg), "Sync failed with HTTP %d", statusCode);
        Failure(MailError::INTERNAL_ERROR, msg);
        return;
    }

    if (body.empty()) {
        // Empty response is valid for initial sync (syncKey=0)
        if (m_syncKey == "0" || m_syncKey.empty()) {
            MojLogInfo(s_log, "Initial sync complete, need to sync again with new key");
        }
        if (!m_localAdds.empty() || !m_localChanges.empty() || !m_localDeletes.empty()) {
            // An empty reply carries no verdict on what we uploaded. Keep the
            // watermark where it is so the same changes go out again next time.
            MojLogWarning(s_log, "Upsync %s: empty reply to a request with local changes; "
                          "they will be sent again", m_collectionClass.c_str());
            m_uploadUnacknowledged = true;
        }
        ProcessSyncResponse();
        return;
    }

    // Parse WBXML response
    ResponseHandler handler(*this);
    WbxmlParser parser(handler);

    if (!parser.HandleInput(reinterpret_cast<const char*>(body.data()),
                            static_cast<unsigned int>(body.size()))) {
        Failure(MailError::INTERNAL_ERROR, "Failed to parse Sync response");
        return;
    }

    ProcessSyncResponse();
}

void SyncCommand::ProcessSyncResponse()
{
    MojLogInfo(s_log, "Processing Sync response: status=%d, newSyncKey=%s",
               m_status, m_newSyncKey.c_str());
    MojLogInfo(s_log, "  Adds: %zu, Changes: %zu, Deletes: %zu, MoreAvailable: %s",
               m_serverAdds.size(), m_serverChanges.size(), m_serverDeletes.size(),
               m_moreAvailable ? "true" : "false");

    // Check sync status
    switch (m_status) {
        case 1:  // Success
            break;

        case 3:  // Invalid sync key
            MojLogWarning(s_log, "Invalid sync key, need to re-sync");
            m_client.SyncKeyInvalid(m_folderServerId);
            if (!ResetInvalidSyncKey("Invalid sync key")) {
                Failure(MailError::INTERNAL_ERROR, "Invalid sync key");
            }
            return;

        case 4:  // Protocol error
            MojLogError(s_log, "Protocol error in Sync of folder %s (sync key %s)",
                        m_folderServerId.c_str(), m_syncKey.c_str());
            if (!RetryRefusedUpload()) {
                Failure(MailError::INTERNAL_ERROR, "Sync protocol error");
            }
            return;

        case 5:  // Server error
            MojLogError(s_log, "Server error in Sync");
            Failure(MailError::INTERNAL_ERROR, "Server error");
            return;

        case 6:  // Error in client request
            MojLogError(s_log, "Client request error in Sync");
            if (!RetryRefusedUpload()) {
                Failure(MailError::INTERNAL_ERROR, "Invalid sync request");
            }
            return;

        case 7:  // Conflict
            MojLogWarning(s_log, "Sync conflict detected");
            break;

        case 8:  // Object not found
            MojLogWarning(s_log, "Object not found in Sync");
            break;

        case 12: // Folder hierarchy changed
            MojLogInfo(s_log, "Folder hierarchy changed");
            m_client.FolderSyncRequired();
            Failure(MailError::INTERNAL_ERROR, "Folder hierarchy changed");
            return;

        default:
            if (m_status != 0) {
                MojLogWarning(s_log, "Unknown sync status: %d", m_status);
            }
            break;
    }

    // A SyncKey=0 request only primes the collection: the server returns the
    // new sync key and NO items. Detect that (the key we just sent was 0/empty)
    // before we adopt the new key.
    bool wasInitialSync = (m_syncKey.empty() || m_syncKey == "0");

    // Update sync key for next sync
    if (!m_newSyncKey.empty()) {
        m_syncKey = m_newSyncKey;
    }

    // For the PIM classes the watermark has to be stored before the client hears
    // about this sync (see FinishSync); SaveItemsToDatabase() starts that once
    // its writes are issued.
    m_completeDeferred = m_upsyncEligible && !wasInitialSync &&
                         GetClient().GetDatabaseInterface().get() != NULL;

    SaveItemsToDatabase();

    // After priming, immediately issue a second Sync with the new key to fetch
    // the actual items. Run() resets the accumulators; the follow-up's key is
    // non-zero so this fires exactly once.
    if (wasInitialSync && m_status == 1 && !m_newSyncKey.empty() && m_newSyncKey != "0") {
        MojLogInfo(s_log, "Initial sync primed (new key %s); fetching items", m_newSyncKey.c_str());
        Run();
        return;
    }

    if (m_completeDeferred) {
        return;  // FinishSync() runs when the upload watermark has been stored
    }

    FinishSync();
}

void SyncCommand::FinishSync()
{
    if (m_finished) {
        return;
    }
    m_finished = true;

    // Notify client of sync results. m_syncKey, not m_newSyncKey: a reply with
    // no changes is empty and carries no key, and handing that on made the
    // client forget the folder's key and download the whole folder again on
    // its next sync.
    m_client.SyncComplete(m_folderServerId, m_syncKey, m_serverAdds, m_serverChanges,
                          m_serverDeletes, m_moreAvailable);

    Complete();
}

bool SyncCommand::ResetInvalidSyncKey(const char* failureText)
{
    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    if (!db) {
        return false;
    }
    m_pendingFailureText = failureText;
    MojErr err = db->UpdateFolderSyncKey(m_failAfterWriteSlot, m_folderId, "0");
    if (err != MojErrNone) {
        MojLogError(s_log, "Sync key reset failed to issue request: %d", (int)err);
        return false;
    }
    return true;
}

MojErr SyncCommand::FailAfterWriteResponse(MojObject& response, MojErr errCode)
{
    (void)response;
    if (errCode != MojErrNone) {
        MojLogError(s_log, "Recovery write failed: %d", (int)errCode);
    }
    Failure(MailError::INTERNAL_ERROR, m_pendingFailureText);
    return MojErrNone;
}

// An Add answered with Status 7 is one the server took from an earlier request
// whose reply never arrived (seen on Exchange Online: it gives no ServerId for
// it and sends the item down as a new one of its own instead). That download
// is the item from here on; the row it was uploaded from would be a second
// copy, and is removed. It has no ServerId, so this is not uploaded as a delete.
void SyncCommand::DropResentAdds()
{
    if (m_addConflicts.empty()) {
        return;
    }
    std::vector<MojObject> ids;
    for (size_t i = 0; i < m_addConflicts.size(); ++i) {
        std::map<std::string, MojObject>::const_iterator idIt = m_clientIdToId.find(m_addConflicts[i]);
        if (idIt != m_clientIdToId.end()) {
            ids.push_back(idIt->second);
        }
    }
    MojLogWarning(s_log, "Upsync %s: the server already had %zu of the new items (a reply was "
                  "lost earlier); keeping its copies", m_collectionClass.c_str(),
                  m_addConflicts.size());
    m_addConflicts.clear();

    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    const MojChar* kind = CollectionKind();
    if (db && kind && !ids.empty()) {
        m_dropResentAddsSlot.cancel();
        ++m_writesPending;
        MojErr err = db->DeleteByIds(m_dropResentAddsSlot, kind, ids);
        if (err != MojErrNone) {
            --m_writesPending;
            MojLogError(s_log, "Removing re-sent rows failed to issue request: %d", (int)err);
        }
    }
}

void SyncCommand::StampUploadedServerIds()
{
    DropResentAdds();
    if (m_addResponses.empty()) {
        return;
    }

    std::vector<MojObject> merges;
    merges.reserve(m_addResponses.size());
    for (std::map<std::string, std::string>::const_iterator it = m_addResponses.begin();
         it != m_addResponses.end(); ++it) {
        std::map<std::string, MojObject>::const_iterator idIt = m_clientIdToId.find(it->first);
        if (idIt == m_clientIdToId.end()) {
            MojLogWarning(s_log, "Upsync: response for unknown ClientId %s", it->first.c_str());
            continue;
        }
        // None of these is in the kind's upsyncRev revSet, so the stamp does not
        // mark the row as changed again.
        MojObject obj;
        obj.put("_id", idIt->second);
        obj.putString("serverId", it->second.c_str());
        obj.put("folderId", m_folderId);
        obj.put("accountId", GetClient().GetAccountId());
        merges.push_back(obj);
    }
    m_addResponses.clear();
    if (merges.empty()) {
        return;
    }

    MojLogInfo(s_log, "Upsync %s: server accepted %zu new items", m_collectionClass.c_str(),
               merges.size());
    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    if (db) {
        m_stampServerIdsSlot.cancel();
        ++m_writesPending;
        MojErr err = db->MergeItems(m_stampServerIdsSlot, merges);
        if (err != MojErrNone) {
            --m_writesPending;
            MojLogError(s_log, "Stamping ServerIds failed to issue request: %d", (int)err);
        }
    }
}

MojErr SyncCommand::StampServerIdsResponse(MojObject& response, MojErr errCode)
{
    (void)response;
    if (errCode != MojErrNone) {
        MojLogError(s_log, "Upsync bookkeeping write failed: %d", (int)errCode);
    }
    WriteDone();
    return MojErrNone;
}

void SyncCommand::FinalizeUpsyncWatermark()
{
    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    const MojChar* kind = CollectionKind();
    const MojChar* scopeProp = NULL;
    MojObject scopeValue;
    MojErr err = MojErrNotFound;

    if (db && kind && UpsyncScope(scopeProp, scopeValue)) {
        // Issued after this cycle's item writes, so the row it returns reflects
        // them: the watermark ends up past our own downsync writes.
        err = db->GetMaxUpsyncRev(m_getMaxUpsyncRevSlot, kind, scopeProp, scopeValue,
                                  UpsyncRevProp(), false);
    } else if (db) {
        // No container yet, hence no rows: an explicit watermark still records
        // that local changes may upload from the next sync on.
        const MojObject none(MojObject::TypeArray);
        err = db->UpdateFolderUpsyncRev(m_updateUpsyncRevSlot, m_folderId,
                                        m_upsyncEnabled ? m_upsyncWatermark : 0, m_sentSupported,
                                        none, none);
    }

    if (err != MojErrNone) {
        MojLogError(s_log, "Upsync: watermark update failed to issue: %d", (int)err);
        FinishSync();
    }
}

namespace {

// The revProp value of the one row a GetMaxUpsyncRev reply holds, or 0.
MojInt64 TopRev(MojObject& response, const MojChar* revProp)
{
    MojObject results;
    MojObject top;
    MojInt64 rev = 0;
    if (response.get("results", results) && results.size() > 0 && results.at(0, top)) {
        top.get(revProp, rev);
    }
    return rev;
}

}  // namespace

MojErr SyncCommand::GetMaxUpsyncRevResponse(MojObject& response, MojErr errCode)
{
    // First answer: the highest revision among the live rows. The deleted rows
    // (which include the ones this sync just deleted on the server's word) need
    // a query of their own, see DatabaseInterface::GetMaxUpsyncRev.
    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    const MojChar* kind = CollectionKind();
    const MojChar* scopeProp = NULL;
    MojObject scopeValue;
    MojErr err = errCode;
    if (err == MojErrNone) {
        m_maxStoredRev = TopRev(response, UpsyncRevProp());
        err = MojErrNotFound;
        if (db && kind && UpsyncScope(scopeProp, scopeValue)) {
            err = db->GetMaxUpsyncRev(m_getMaxDeletedRevSlot, kind, scopeProp, scopeValue,
                                      UpsyncRevProp(), true);
        }
    }
    if (err != MojErrNone) {
        // Without the highest revision the watermark cannot be placed past this
        // sync's own writes, and a watermark that is too low would upload rows
        // nobody edited. Leave it as it is and try again on the next sync.
        MojLogError(s_log, "Upsync: GetMaxUpsyncRev failed: %d; watermark left unchanged",
                    (int)err);
        FinishSync();
    }
    return MojErrNone;
}

MojErr SyncCommand::GetMaxDeletedRevResponse(MojObject& response, MojErr errCode)
{
    if (errCode != MojErrNone) {
        MojLogError(s_log, "Upsync: GetMaxUpsyncRev (deleted) failed: %d; watermark left unchanged",
                    (int)errCode);
        FinishSync();
        return MojErrNone;
    }

    MojInt64 maxRev = m_upsyncEnabled ? m_upsyncWatermark : 0;
    if (m_maxGatheredRev > maxRev) {
        maxRev = m_maxGatheredRev;
    }
    if (m_maxStoredRev > maxRev) {
        maxRev = m_maxStoredRev;
    }
    const MojInt64 deletedRev = TopRev(response, UpsyncRevProp());
    if (deletedRev > maxRev) {
        maxRev = deletedRev;
    }

    m_newWatermark = maxRev;
    m_otherChangeRev = 0;
    m_scanPage = MojDbQuery::Page();
    ScanForOtherChanges();
    return MojErrNone;
}

// The highest revision is past this sync's own writes, which is what it is for,
// but also past anything an app wrote while the sync ran: a row edited after
// it was gathered, or a contact created while the folder had no watermark yet.
// Stored like that, the edit would never be uploaded. So read what changed
// since the old watermark once more: a row whose revision is neither the one
// it was uploaded with nor one of our own writes was changed by someone else.
void SyncCommand::ScanForOtherChanges()
{
    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    const MojChar* kind = CollectionKind();
    const MojChar* scopeProp = NULL;
    MojObject scopeValue;
    MojErr err = MojErrNotFound;
    if (db && kind && UpsyncScope(scopeProp, scopeValue)) {
        m_scanSlot.cancel();    // may be called from this slot's own handler (next page)
        err = db->GetLocalChanges(m_scanSlot, kind, scopeProp, scopeValue, UpsyncRevProp(),
                                  m_upsyncEnabled ? m_upsyncWatermark : 0, m_scanPage);
    }
    if (err != MojErrNone) {
        MojLogError(s_log, "Upsync: reading the changed rows failed to issue: %d; "
                    "watermark left unchanged", (int)err);
        FinishSync();
    }
}

MojErr SyncCommand::ScanForOtherChangesResponse(MojObject& response, MojErr errCode)
{
    if (errCode != MojErrNone) {
        // As for the highest revision: better no new watermark than a wrong one.
        MojLogError(s_log, "Upsync: reading the changed rows failed: %d; watermark left unchanged",
                    (int)errCode);
        FinishSync();
        return MojErrNone;
    }

    MojObject results;
    if (response.get("results", results)) {
        for (MojObject::ConstArrayIterator it = results.arrayBegin();
             it != results.arrayEnd(); ++it) {
            const MojObject& row = *it;

            MojInt64 rev = 0;
            if (!row.get(UpsyncRevProp(), rev) || m_ownRevs.count(rev) > 0) {
                continue;
            }

            // Same rule as the gather: another folder's row is not ours to judge.
            MojObject rowFolder;
            const bool hasFolder = row.get("folderId", rowFolder) && !rowFolder.undefined() &&
                                   !rowFolder.null();
            if (hasFolder ? (rowFolder != m_folderId) : !m_isDefaultFolder) {
                continue;
            }

            bool deleted = false;
            row.get("_del", deleted);
            MojString serverId;
            bool haveServerId = false;
            if (row.get("serverId", serverId, haveServerId) != MojErrNone || serverId.empty()) {
                haveServerId = false;
            }

            if (deleted) {
                // Deleted on the server's word (that write reports no revision),
                // or never known to the server: nothing to upload.
                if (!haveServerId || m_ownDeletedServerIds.count(std::string(serverId.data())) > 0) {
                    continue;
                }
            }
            if (!m_upsyncEnabled && (deleted || haveServerId)) {
                // No watermark until now: what carries a ServerId came from the
                // server at some point. Only a row made here is news to it.
                continue;
            }

            if (m_otherChangeRev == 0 || rev < m_otherChangeRev) {
                m_otherChangeRev = rev;
            }
            MojObject id;
            if (deleted) {
                m_otherDeletedServerIds.push(MojObject(serverId));
            } else if (row.get("_id", id)) {
                m_otherChangedIds.push(id);
            }
        }
    }

    if (DatabaseAdapter::GetNextPage(response, m_scanPage)) {
        ScanForOtherChanges();
        return MojErrNone;
    }

    // The folder record names those rows, and the next sync uploads them
    // along with what is above the watermark. Too many to name (a first sync
    // onto a collection that was filled here): then the watermark stays just
    // below the first of them instead, and what this sync wrote above that
    // point goes to the server once more as a Change.
    MojInt64 watermark = m_newWatermark;
    const size_t others = m_otherChangedIds.size() + m_otherDeletedServerIds.size();
    if (others > kMaxPendingRows) {
        if (m_otherChangeRev - 1 < watermark) {
            watermark = m_otherChangeRev - 1;
        }
        m_otherChangedIds = MojObject(MojObject::TypeArray);
        m_otherDeletedServerIds = MojObject(MojObject::TypeArray);
    }
    if (others > 0) {
        MojLogInfo(s_log, "Upsync %s: %zu rows changed here while syncing; they are uploaded by "
                   "the next sync", m_collectionClass.c_str(), others);
    }

    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    MojErr err = MojErrNotFound;
    if (db) {
        err = db->UpdateFolderUpsyncRev(m_updateUpsyncRevSlot, m_folderId, watermark, m_sentSupported,
                                        m_otherChangedIds, m_otherDeletedServerIds);
    }
    if (err != MojErrNone) {
        MojLogError(s_log, "UpdateFolderUpsyncRev failed to issue request: %d", (int)err);
        FinishSync();
    }
    return MojErrNone;
}

MojErr SyncCommand::UpdateFolderUpsyncRevResponse(MojObject& response, MojErr errCode)
{
    (void)response;
    if (errCode != MojErrNone) {
        MojLogError(s_log, "UpdateFolderUpsyncRev failed: %d", (int)errCode);
    }
    FinishSync();
    return MojErrNone;
}

SyncCommand::FilterType SyncCommand::FilterTypeForDays(int days)
{
    // days == 0 is the "All / forever" option (AccountPreferences.LOOKBACK_FOREVER),
    // not zero days. Otherwise snap to the nearest EAS window at or above the
    // requested days so the user never sees less mail than they asked for.
    if (days <= 0)  return Filter_All;
    if (days <= 1)  return Filter_1Day;
    if (days <= 3)  return Filter_3Days;
    if (days <= 7)  return Filter_1Week;
    if (days <= 14) return Filter_2Weeks;
    if (days <= 31) return Filter_1Month;
    if (days <= 93) return Filter_3Months;
    return Filter_6Months;
}

const MojChar* SyncCommand::CollectionKind() const
{
    if (m_collectionClass == "Email") {
        return "com.palm.email.eas:1";
    } else if (m_collectionClass == "Calendar") {
        // Must match the subkind BuildDbObject writes (EasEventAdapter), whose
        // EventByServer index is [folderId, serverId] — the dedup/delete keys.
        return "com.palm.calendarevent.eas:1";
    } else if (m_collectionClass == "Contacts") {
        return "com.palm.contact.eas:1";
    } else if (m_collectionClass == "Tasks") {
        // The .eas subkind core-apps ships with the Tasks app: what the app
        // writes for a task in an EAS list, with the syncRev revSet upsync reads.
        return EasTaskAdapter::EAS_TASK_KIND;
    }
    return NULL;  // unmapped class (e.g. Notes) — not stored / not deduped
}

void SyncCommand::SaveItemsToDatabase()
{
    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    if (!db) {
        return;
    }

    const bool haveUpserts = !m_serverAdds.empty() || !m_serverChanges.empty();
    const MojChar* kind = CollectionKind();

    // Resolve the collection's container BEFORE dedup. Two reasons: every task/event
    // upsert must carry its taskListId/calendarId (a missing one hides the item from
    // the Tasks/Calendar app), and the Tasks dedup is scoped by taskListId — which
    // we only know after the task list is resolved.
    //
    // Tasks (com.palm.task:1) carry a required taskListId. Resolve the account's
    // single EAS task list once (find, else create); the response handlers re-enter
    // SaveItemsToDatabase() with m_taskListId set.
    if (m_collectionClass == "Tasks" && haveUpserts && !m_taskListResolved) {
        MojErr err = db->GetTaskList(m_getTaskListSlot, GetClient().GetAccountId());
        if (err != MojErrNone) {
            MojLogError(s_log, "GetTaskList failed to issue request: %d", (int)err);
            m_taskListResolved = true;  // give up resolving; store will log any failure
        } else {
            return;  // resume in GetTaskListResponse()
        }
    }

    // Calendar events need a calendarId pointing at a com.palm.calendar record.
    // Resolve the account's single EAS calendar once (find, else create); the
    // response handlers re-enter SaveItemsToDatabase() with m_calendarId set.
    if (m_collectionClass == "Calendar" && haveUpserts && !m_calendarResolved) {
        if (GetClient().HasCachedCalendarId()) {
            // Another window already resolved it this session — reuse, no DB round
            // trip and no chance of creating a second calendar.
            m_calendarId = GetClient().CachedCalendarId();
            m_calendarResolved = true;
        } else {
            MojErr err = db->GetCalendar(m_getCalendarSlot, GetClient().GetAccountId());
            if (err != MojErrNone) {
                MojLogError(s_log, "GetCalendar failed to issue request: %d", (int)err);
                m_calendarResolved = true;  // give up resolving; events still store
            } else {
                return;  // resume in GetCalendarResponse()
            }
        }
    }

    // Dedup: before the first store, map this collection's existing serverId -> _id
    // so a re-synced Add or a server <Change> updates the existing row (merge)
    // instead of inserting a duplicate (blind put). Without this, routine pushes and
    // any re-prime multiply every item. Scope is kind-specific: Tasks use their
    // taskListId (com.palm.task.eas:1 indexes [taskListId, serverId], not
    // folderId), everything else uses folderId. Resolved once;
    // GetExistingIdsResponse pages through the collection (db8 caps a find at
    // 500) filling m_existingIds, then re-enters here.
    if (haveUpserts && kind != NULL && !m_existingIdsResolved) {
        const MojChar* scopeProp = _T("folderId");
        MojObject scopeValue = m_folderId;
        if (m_collectionClass == "Tasks") {
            scopeProp = _T("taskListId");
            scopeValue = m_taskListId;
        }
        if (scopeValue.undefined()) {
            // No scope (e.g. the task list never resolved) — skip dedup rather than
            // run an unscoped query that would match the whole kind.
            m_existingIdsResolved = true;
        } else {
            MojErr err = db->GetItemsByServerIds(m_getExistingIdsSlot, scopeProp,
                                                 scopeValue, kind, m_existingIdsPage);
            if (err != MojErrNone) {
                MojLogError(s_log, "GetItemsByServerIds failed to issue request: %d", (int)err);
                m_existingIdsResolved = true;  // fall through to plain put; dedup skipped
            } else {
                return;  // resume in GetExistingIdsResponse()
            }
        }
    }

    std::vector<MojObject> upserts;
    upserts.reserve(m_serverAdds.size() + m_serverChanges.size());
    upserts.insert(upserts.end(), m_serverAdds.begin(), m_serverAdds.end());
    upserts.insert(upserts.end(), m_serverChanges.begin(), m_serverChanges.end());

    // Stamp the resolved task list onto every task so it satisfies the
    // com.palm.task:1 required-property schema.
    if (m_collectionClass == "Tasks" && !m_taskListId.undefined()) {
        for (size_t i = 0; i < upserts.size(); ++i) {
            upserts[i].put("taskListId", m_taskListId);
        }
    }
    // Stamp the resolved calendar onto every event, or the Calendar app has no
    // calendar to show it under and the event stays invisible.
    if (m_collectionClass == "Calendar" && !m_calendarId.undefined()) {
        for (size_t i = 0; i < upserts.size(); ++i) {
            upserts[i].put("calendarId", m_calendarId);
        }
    }
    // The server may answer an Add of ours with a Change for the new item in
    // the same reply (Exchange does, for every event: it fills in the UID, the
    // organizer and a default reminder). The row has no serverId stored yet, so
    // tell the lookup below which row each new ServerId belongs to.
    for (std::map<std::string, std::string>::const_iterator it = m_addResponses.begin();
         it != m_addResponses.end(); ++it) {
        std::map<std::string, MojObject>::const_iterator idIt = m_clientIdToId.find(it->first);
        if (idIt != m_clientIdToId.end()) {
            m_existingIds[it->second] = idIt->second;
        }
    }

    // Split the batch by whether the serverId already exists in this folder
    // (m_existingIds, resolved above): existing -> merge (update in place, which
    // preserves db fields a partial <Change> omits, e.g. body/subject on a
    // read-flag flip); new -> put (create). This is what stops a re-synced Add or
    // a server <Change> from inserting a duplicate row. An unmapped class has no
    // dedup map, so everything falls through to a plain create as before.
    std::vector<MojObject> creates;
    std::vector<MojObject> merges;
    size_t changesWithoutRow = 0;
    creates.reserve(upserts.size());
    for (size_t i = 0; i < upserts.size(); ++i) {
        MojString serverId;
        bool found = false;
        if (upserts[i].get("serverId", serverId, found) == MojErrNone && found) {
            std::map<std::string, MojObject>::const_iterator it =
                m_existingIds.find(std::string(serverId.data()));
            if (it != m_existingIds.end()) {
                upserts[i].put("_id", it->second);
                merges.push_back(upserts[i]);
                continue;
            }
        }
        if (i >= m_serverAdds.size() && m_existingIdsComplete) {
            // A <Change> for an item with no row here: one this side deleted
            // while the change was on its way. From 16.0 a Change carries only
            // what changed, so storing it would leave a row with a ServerId
            // and little else (seen: empty events after a bulk delete).
            ++changesWithoutRow;
            continue;
        }
        creates.push_back(upserts[i]);
    }
    if (changesWithoutRow > 0) {
        MojLogInfo(s_log, "Ignored %zu server changes to items that are not stored here",
                   changesWithoutRow);
    }
    m_putServerIds.clear();
    if (!creates.empty()) {
        // The reply lists the new rows in this order; PutItemsResponse() adds
        // them to m_existingIds, so that a <Change> for one of them in a later
        // reply of this command finds its row.
        for (size_t i = 0; i < creates.size(); ++i) {
            MojString serverId;
            bool found = false;
            (void)creates[i].get("serverId", serverId, found);
            m_putServerIds.push_back(found ? std::string(serverId.data()) : std::string());
        }
        ++m_writesPending;
        MojErr err = db->PutItems(m_putItemsSlot, creates);
        if (err != MojErrNone) {
            --m_writesPending;
            m_putServerIds.clear();
            MojLogError(s_log, "PutItems failed to issue request: %d", (int)err);
        }
    }
    if (!merges.empty()) {
        ++m_writesPending;
        MojErr err = db->MergeItems(m_mergeItemsSlot, merges);
        if (err != MojErrNone) {
            --m_writesPending;
            MojLogError(s_log, "MergeItems failed to issue request: %d", (int)err);
        }
    }

    if (!m_serverDeletes.empty()) {
        // Delete against the kind matching this collection class (see
        // BuildDbObject()). An unmapped class (e.g. Notes) has no kind, so its
        // deletes are skipped rather than run against the wrong kind.
        if (kind) {
            m_ownDeletedServerIds.insert(m_serverDeletes.begin(), m_serverDeletes.end());
            ++m_writesPending;
            MojErr err = db->DeleteItemsByServerIds(m_deleteItemsSlot, m_folderId,
                                                    m_serverDeletes, kind);
            if (err != MojErrNone) {
                --m_writesPending;
                MojLogError(s_log, "DeleteItemsByServerIds failed to issue request: %d", (int)err);
            }
        }
    }

    // Persist the advanced syncKey onto the folder record. Without this the key
    // lives only in memory (EasClient::SyncComplete) and every service restart
    // reloads the folder with an empty key, re-priming from scratch and
    // duplicating every item. Issued alongside the PutItems above: both pending
    // async requests keep this command alive until their callbacks fire (the
    // same reason the item put safely outlives ProcessSyncResponse's Complete()).
    // Only a real, non-initial key is worth storing.
    if (!m_syncKey.empty() && m_syncKey != "0") {
        ++m_writesPending;
        MojErr err = db->UpdateFolderSyncKey(m_updateFolderSyncKeySlot, m_folderId, m_syncKey);
        if (err != MojErrNone) {
            --m_writesPending;
            MojLogError(s_log, "UpdateFolderSyncKey failed to issue request: %d", (int)err);
        }
    }

    // Upsync bookkeeping, after the item writes above so it is ordered behind
    // them: tie the rows the server just accepted to their ServerIds. What
    // follows (the next batch, or the upload watermark, which also completes
    // the command) waits until the database has answered these writes: their
    // replies say which rows and revisions are ours.
    StampUploadedServerIds();
    if (m_completeDeferred) {
        if (m_writesPending > 0) {
            m_waitingForWrites = true;
        } else {
            AfterWrites();
        }
    }
}

void SyncCommand::WriteDone()
{
    if (m_writesPending == 0) {
        return;
    }
    --m_writesPending;
    if (m_writesPending == 0 && m_waitingForWrites) {
        m_waitingForWrites = false;
        AfterWrites();
    }
}

void SyncCommand::AfterWrites()
{
    if (ContinueUpload()) {
        return;
    }
    if (m_uploadUnacknowledged || m_gatherFailed) {
        // The watermark stays: moved to the highest revision, it would
        // step over local changes the server has not taken, or that
        // could not even be read, and they would never be uploaded.
        FinishSync();
    } else {
        FinalizeUpsyncWatermark();
    }
}

void SyncCommand::NoteOwnRevs(MojObject& response, const std::vector<std::string>* newServerIds)
{
    MojObject results;
    if (!response.get("results", results)) {
        return;
    }
    size_t i = 0;
    for (MojObject::ConstArrayIterator it = results.arrayBegin(); it != results.arrayEnd(); ++it, ++i) {
        MojInt64 rev = 0;
        if (it->get("rev", rev)) {
            m_ownRevs.insert(rev);
        }
        MojObject id;
        if (newServerIds && i < newServerIds->size() && !(*newServerIds)[i].empty() &&
            it->get("id", id)) {
            m_existingIds[(*newServerIds)[i]] = id;
        }
    }
}

MojErr SyncCommand::PutItemsResponse(MojObject& response, MojErr errCode)
{
    if (errCode != MojErrNone) {
        MojLogError(s_log, "PutItems failed: %d", (int)errCode);
    } else {
        MojLogDebug(s_log, "Items saved to database");
        NoteOwnRevs(response, &m_putServerIds);
    }
    m_putServerIds.clear();
    WriteDone();
    return MojErrNone;
}

MojErr SyncCommand::MergeItemsResponse(MojObject& response, MojErr errCode)
{
    if (errCode != MojErrNone) {
        MojLogError(s_log, "MergeItems failed: %d", (int)errCode);
    } else {
        NoteOwnRevs(response, NULL);
    }
    WriteDone();
    return MojErrNone;
}

MojErr SyncCommand::DeleteItemsResponse(MojObject& response, MojErr errCode)
{
    (void)response;
    if (errCode != MojErrNone) {
        MojLogError(s_log, "DeleteItemsByServerIds failed: %d", (int)errCode);
    } else {
        MojLogDebug(s_log, "Items deleted from database");
    }
    WriteDone();
    return MojErrNone;
}

MojErr SyncCommand::UpdateFolderSyncKeyResponse(MojObject& response, MojErr errCode)
{
    (void)response;
    if (errCode != MojErrNone) {
        MojLogError(s_log, "UpdateFolderSyncKey failed: %d", (int)errCode);
    } else {
        MojLogDebug(s_log, "Folder syncKey persisted");
    }
    WriteDone();
    return MojErrNone;
}

// Find query on the account's EAS task list. If one exists, cache its _id and
// resume the store; otherwise create one (CreateTaskListResponse resumes).
MojErr SyncCommand::GetTaskListResponse(MojObject& response, MojErr errCode)
{
    if (errCode != MojErrNone) {
        MojLogError(s_log, "GetTaskList failed: %d", (int)errCode);
        m_taskListResolved = true;  // store anyway; a failure will be logged
        SaveItemsToDatabase();
        return MojErrNone;
    }

    MojObject results;
    MojObject first;
    if (response.get("results", results) && results.at(0, first)) {
        MojObject id;
        if (first.get("_id", id)) {
            m_taskListId = id;
        }
        m_taskListResolved = true;
        MojLogInfo(s_log, "Using existing EAS task list for Tasks sync");
        SaveItemsToDatabase();
        return MojErrNone;
    }

    // No task list yet — create one for this account.
    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    if (!db) {
        m_taskListResolved = true;
        return MojErrNone;
    }

    MojObject taskList;
    taskList.putString("_kind", "com.palm.tasklist.eas:1");
    taskList.putString("name", "Tasks");
    taskList.put("accountId", GetClient().GetAccountId());

    std::vector<MojObject> items;
    items.push_back(taskList);
    MojErr err = db->PutItems(m_createTaskListSlot, items);
    if (err != MojErrNone) {
        MojLogError(s_log, "Create task list failed to issue request: %d", (int)err);
        m_taskListResolved = true;
        SaveItemsToDatabase();
    }
    return MojErrNone;
}

MojErr SyncCommand::CreateTaskListResponse(MojObject& response, MojErr errCode)
{
    if (errCode != MojErrNone) {
        MojLogError(s_log, "Create task list failed: %d", (int)errCode);
    } else {
        // db8 put returns results[].id (not _id).
        MojObject results;
        MojObject first;
        if (response.get("results", results) && results.at(0, first)) {
            MojObject id;
            if (first.get("id", id)) {
                m_taskListId = id;
                MojLogInfo(s_log, "Created EAS task list for Tasks sync");
            }
        }
    }
    m_taskListResolved = true;
    SaveItemsToDatabase();
    return MojErrNone;
}

// Find query on the account's EAS calendar. If one exists, cache its _id and
// resume the store; otherwise create one (CreateCalendarResponse resumes).
MojErr SyncCommand::GetCalendarResponse(MojObject& response, MojErr errCode)
{
    if (errCode != MojErrNone) {
        MojLogError(s_log, "GetCalendar failed: %d", (int)errCode);
        m_calendarResolved = true;  // store anyway; events just won't be visible
        SaveItemsToDatabase();
        return MojErrNone;
    }

    MojObject results;
    MojObject first;
    if (response.get("results", results) && results.at(0, first)) {
        MojObject id;
        if (first.get("_id", id)) {
            m_calendarId = id;
            GetClient().SetCachedCalendarId(id);
        }
        m_calendarResolved = true;
        MojLogInfo(s_log, "Using existing EAS calendar for Calendar sync");
        SaveItemsToDatabase();
        return MojErrNone;
    }

    // No calendar yet — create one for this account.
    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    if (!db) {
        m_calendarResolved = true;
        return MojErrNone;
    }

    MojObject calendar;
    calendar.putString("_kind", "com.palm.calendar.eas:1");
    calendar.putString("name", "Exchange");
    calendar.put("accountId", GetClient().GetAccountId());
    // The Calendar app only renders events from a calendar flagged visible, and
    // expects a colour; without these the calendar (and all its events) stay hidden.
    calendar.putBool("visible", true);
    calendar.putString("color", "blue");
    calendar.putBool("excludeFromAll", false);
    calendar.putBool("isReadOnly", false);

    std::vector<MojObject> items;
    items.push_back(calendar);
    MojErr err = db->PutItems(m_createCalendarSlot, items);
    if (err != MojErrNone) {
        MojLogError(s_log, "Create calendar failed to issue request: %d", (int)err);
        m_calendarResolved = true;
        SaveItemsToDatabase();
    }
    return MojErrNone;
}

MojErr SyncCommand::CreateCalendarResponse(MojObject& response, MojErr errCode)
{
    if (errCode != MojErrNone) {
        MojLogError(s_log, "Create calendar failed: %d", (int)errCode);
    } else {
        // db8 put returns results[].id (not _id).
        MojObject results;
        MojObject first;
        if (response.get("results", results) && results.at(0, first)) {
            MojObject id;
            if (first.get("id", id)) {
                m_calendarId = id;
                GetClient().SetCachedCalendarId(id);
                MojLogInfo(s_log, "Created EAS calendar for Calendar sync");
            }
        }
    }
    m_calendarResolved = true;
    SaveItemsToDatabase();
    return MojErrNone;
}

// Dedup lookup result: map each existing record's serverId -> _id (accumulating
// across pages, since db8 caps a find at 500 rows), then re-enter the store so
// matching upserts are merged in place instead of duplicated.
MojErr SyncCommand::GetExistingIdsResponse(MojObject& response, MojErr errCode)
{
    if (errCode != MojErrNone) {
        // Non-fatal: without the map every item is created (pre-fix behaviour).
        MojLogError(s_log, "GetItemsByServerIds failed: %d", (int)errCode);
        m_existingIdsResolved = true;
        SaveItemsToDatabase();
        return MojErrNone;
    }

    bool complete = true;
    MojObject results;
    if (response.get("results", results)) {
        MojObject::ConstArrayIterator it = results.arrayBegin();
        for (; it != results.arrayEnd(); ++it) {
            MojObject id;
            MojString serverId;
            bool haveSid = false;
            if (it->get("_id", id) &&
                it->get("serverId", serverId, haveSid) == MojErrNone && haveSid) {
                m_existingIds[std::string(serverId.data())] = id;
            }
        }
    }

    // More than one page of items? Fetch the next before deciding anything, or a
    // re-synced item beyond row 500 would be treated as new and duplicated. Use the
    // same kind-aware scope as the initial query (taskListId for Tasks, else folderId).
    if (DatabaseAdapter::GetNextPage(response, m_existingIdsPage)) {
        DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
        if (db) {
            const MojChar* scopeProp = _T("folderId");
            MojObject scopeValue = m_folderId;
            if (m_collectionClass == "Tasks") {
                scopeProp = _T("taskListId");
                scopeValue = m_taskListId;
            }
            // Re-issued from this slot's own handler.
            m_getExistingIdsSlot.cancel();
            MojErr err = db->GetItemsByServerIds(m_getExistingIdsSlot, scopeProp,
                                                 scopeValue, CollectionKind(), m_existingIdsPage);
            if (err == MojErrNone) {
                return MojErrNone;  // resume here with the next page
            }
            MojLogError(s_log, "GetItemsByServerIds (next page) failed: %d", (int)err);
        }
        // fall through and store with whatever we gathered
        complete = false;
    }

    MojLogInfo(s_log, "Dedup: %zu existing items mapped by serverId in this collection",
               m_existingIds.size());
    m_existingIdsComplete = complete;
    m_existingIdsResolved = true;
    SaveItemsToDatabase();
    return MojErrNone;
}

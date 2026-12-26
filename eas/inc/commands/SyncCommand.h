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

#ifndef SYNCCOMMAND_H_
#define SYNCCOMMAND_H_

#include "commands/EasCommand.h"
#include "core/MojObject.h"
#include "db/MojDbClient.h"
#include "db/MojDbQuery.h"
#include <vector>
#include <string>
#include <map>

/**
 * SyncCommand - Synchronize collection items (emails, contacts, calendar, tasks)
 *
 * The main workhorse command for EAS. Handles bidirectional sync of
 * items in a collection (folder).
 *
 * Protocol: [MS-ASCMD] Section 2.2.1.21
 */
class SyncCommand : public EasNetworkCommand
{
public:
    // Sync filter types (how much history to sync)
    enum FilterType {
        Filter_All          = 0,
        Filter_1Day         = 1,
        Filter_3Days        = 2,
        Filter_1Week        = 3,
        Filter_2Weeks       = 4,
        Filter_1Month       = 5,
        Filter_3Months      = 6,
        Filter_6Months      = 7
    };

    // Body preference types
    enum BodyType {
        Body_PlainText      = 1,
        Body_HTML           = 2,
        Body_RTF            = 3,
        Body_MIME           = 4
    };

    SyncCommand(EasClient& client, const MojObject& folderId);
    virtual ~SyncCommand();

    // Map an account's sync-window preference (syncWindowDays, as set by the email
    // app's "Show Email" picker: 1/3/7/14/30, or 0 = forever/All) to the EAS
    // AirSync FilterType. Mirrors the legacy connector's EasAccount::
    // DaysToFilterTypeString. The per-class legality clamp still happens in
    // GenerateOptions() (Contacts/Tasks reject any filter; Calendar rejects the
    // short windows), so this only has to express the user's chosen email window.
    static FilterType FilterTypeForDays(int days);

    // Configuration
    void SetFilterType(FilterType filter) { m_filterType = filter; }
    void SetBodyType(BodyType type) { m_bodyType = type; }
    void SetTruncationSize(int size) { m_truncationSize = size; }
    void SetWindowSize(int size) { m_windowSize = size; }
    void SetGetChanges(bool get) { m_getChanges = get; }
    // Server-side collection identity — MUST be set by the caller (from the
    // EasFolder this sync targets) before Run(). Without these the request goes
    // out with an empty <CollectionId>/<Class>, which the server will reject.
    void SetFolderServerId(const std::string& id) { m_folderServerId = id; }
    void SetCollectionClass(const std::string& cls) { m_collectionClass = cls; }
    void SetSyncKey(const std::string& key) { m_syncKey = key; }

    // Results
    bool HasMoreAvailable() const { return m_moreAvailable; }
    const std::string& GetNewSyncKey() const { return m_newSyncKey; }

    // Items received from server
    const std::vector<MojObject>& GetAddedItems() const { return m_serverAdds; }
    const std::vector<MojObject>& GetChangedItems() const { return m_serverChanges; }
    const std::vector<std::string>& GetDeletedItems() const { return m_serverDeletes; }

    virtual void Run();

protected:
    virtual void HandleHttpResponse(int statusCode,
                                    const std::vector<unsigned char>& body);

    static MojLogger s_log;

private:
    class ResponseHandler;

    void GenerateSyncRequest(class WbxmlEncoder& encoder);
    void GenerateCollectionRequest(class WbxmlEncoder& encoder);
    void GenerateOptions(class WbxmlEncoder& encoder);
    void GenerateLocalChanges(class WbxmlEncoder& encoder);

    void ProcessSyncResponse();

    // db8 persistence, fired from ProcessSyncResponse before notifying the client
    // (see EasClient::SyncComplete's comment on why this lives here, not there).
    void SaveItemsToDatabase();
    MojErr PutItemsResponse(MojObject& response, MojErr errCode);
    MojErr DeleteItemsResponse(MojObject& response, MojErr errCode);

    // Tasks require a taskListId pointing at a com.palm.tasklist record. Before
    // the first Task store, find the account's EAS task list (or create one) and
    // cache its _id; GetTaskListResponse/CreateTaskListResponse re-enter
    // SaveItemsToDatabase once it is known.
    MojErr GetTaskListResponse(MojObject& response, MojErr errCode);
    MojErr CreateTaskListResponse(MojObject& response, MojErr errCode);

    // Calendar events require a calendarId pointing at a com.palm.calendar record,
    // or the Calendar app shows no calendar and no events. Before the first event
    // store, find the account's EAS calendar (or create one) and cache its _id;
    // GetCalendarResponse/CreateCalendarResponse re-enter SaveItemsToDatabase.
    MojErr GetCalendarResponse(MojObject& response, MojErr errCode);
    MojErr CreateCalendarResponse(MojObject& response, MojErr errCode);

    // Persist this folder's advanced syncKey to db8 so a restart resumes
    // incrementally instead of re-priming (which duplicates every item).
    MojErr UpdateFolderSyncKeyResponse(MojObject& response, MojErr errCode);

    // Dedup: before storing, look up which upsert serverIds already exist in this
    // folder; GetExistingIdsResponse stamps the existing _id onto the matching
    // objects and routes them to a merge (update-in-place) instead of a blind put
    // (create), so a re-synced Add or a server <Change> updates the row rather than
    // inserting a duplicate. Re-enters SaveItemsToDatabase once resolved.
    MojErr GetExistingIdsResponse(MojObject& response, MojErr errCode);

    // db8 kind for this sync's collection class (same mapping used for deletes),
    // or NULL for an unmapped class (e.g. Notes) whose items aren't stored.
    const MojChar* CollectionKind() const;

    // Collection info
    MojObject           m_folderId;
    std::string         m_folderServerId;
    std::string         m_collectionClass;
    std::string         m_syncKey;
    std::string         m_newSyncKey;

    // Sync options
    FilterType          m_filterType;
    BodyType            m_bodyType;
    int                 m_truncationSize;
    int                 m_windowSize;
    bool                m_getChanges;

    // Response state
    int                 m_status;
    bool                m_moreAvailable;

    // Items received from server
    std::vector<MojObject>      m_serverAdds;
    std::vector<MojObject>      m_serverChanges;
    std::vector<std::string>    m_serverDeletes;

    // Pending local changes to upload
    std::vector<MojObject>  m_localAdds;
    std::vector<MojObject>  m_localChanges;
    std::vector<MojObject>  m_localDeletes;

    // Task list resolution (Tasks class only)
    MojObject           m_taskListId;        // undefined until resolved
    bool                m_taskListResolved;

    // Calendar resolution (Calendar class only)
    MojObject           m_calendarId;        // undefined until resolved
    bool                m_calendarResolved;

    // Dedup: resolved once per save; holds the existing serverId->_id mapping found
    // in this folder so matching upserts become merges instead of duplicate creates.
    bool                m_existingIdsResolved;
    std::map<std::string, MojObject>  m_existingIds;
    MojDbQuery::Page    m_existingIdsPage;   // paging cursor for the dedup lookup

    MojDbClient::Signal::Slot<SyncCommand>  m_putItemsSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_mergeItemsSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_deleteItemsSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_getTaskListSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_createTaskListSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_getCalendarSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_createCalendarSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_updateFolderSyncKeySlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_getExistingIdsSlot;
};

#endif /* SYNCCOMMAND_H_ */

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
#include <set>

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

    // --- PIM upsync (device -> server) -------------------------------------
    // True for the classes we upload local changes for (Calendar/Contacts/Tasks).
    bool IsPimUpsyncClass() const;
    // Kick off the async gather of local Adds/Changes/Deletes: read the folder's
    // last-upload watermark, then query rows whose content changed (or that were
    // deleted) since it. On completion, builds and sends the Sync request.
    void GatherLocalChanges();
    MojErr GetWatermarkResponse(MojObject& response, MojErr errCode);
    // With the folder record read and a real sync key in hand: gather the local
    // changes (or prime again with <Supported> first), then send the request.
    void GatherOrSend();
    // The gather is scoped by the container an app files a new row under (see
    // UpsyncScope); resolve the account's calendar / task list first if needed.
    void ResolveScopeAndGather();
    MojErr GetScopeResponse(MojObject& response, MojErr errCode);
    void StartLocalChangesQuery();
    MojErr GatherLocalChangesResponse(MojObject& response, MojErr errCode);
    // One gathered row: file it as an Add, a Change or a Delete to upload.
    void TakeLocalRow(const MojObject& row);
    // Rows the sync before this one found changed while it ran (see
    // ScanForOtherChanges): they are at or below the watermark, so the folder
    // record lists them and they are read by id.
    MojErr GetPendingRowsResponse(MojObject& response, MojErr errCode);
    void FinishGather();
    // Property/value that scopes this class's rows for the gather: calendarId,
    // taskListId or accountId. False while the container is still unknown.
    bool UpsyncScope(const MojChar*& propOut, MojObject& valueOut) const;
    // Name of the kind's revSet that tracks local content changes.
    const MojChar* UpsyncRevProp() const;
    // Contacts are primed with a <Supported> list so the properties this client
    // does not model survive a <Change> from it.
    bool NeedsSupported() const;
    void EncodeApplicationData(const MojObject& dbObj, class WbxmlEncoder& encoder, bool isAdd);
    // The server refused the whole request while it carried local changes: step
    // the watermark over them so one bad item cannot stall the folder for good.
    // Returns true when a write was issued; the command then fails from
    // FailAfterWriteResponse() instead of at once.
    // The server no longer knows our sync key: store "0" so the next sync primes
    // the collection again (items are merged onto the stored rows by serverId).
    bool ResetInvalidSyncKey(const char* failureText);
    MojErr FailAfterWriteResponse(MojObject& response, MojErr errCode);
    // Build the WBXML Sync request and send it (the path Run() takes once any
    // local-change gather has finished, and directly for non-PIM / initial sync).
    void BuildAndSendRequest();
    // After the server acks our uploaded Adds (<Responses>), stamp the returned
    // ServerIds onto the matching local rows so later syncs treat them as Changes.
    void StampUploadedServerIds();
    MojErr StampServerIdsResponse(MojObject& response, MojErr errCode);
    // Advance the folder's upload watermark past everything written this cycle
    // (our own downsync writes included) so none of it re-uploads next time.
    void FinalizeUpsyncWatermark();
    MojErr GetMaxUpsyncRevResponse(MojObject& response, MojErr errCode);
    MojErr GetMaxDeletedRevResponse(MojObject& response, MojErr errCode);
    // Last step before the watermark is stored: read the rows changed since
    // the old one again and look for a change that is not this command's own.
    void ScanForOtherChanges();
    MojErr ScanForOtherChangesResponse(MojObject& response, MojErr errCode);
    void DropResentAdds();
    void TakeUploadSlice();
    void SendNextUploadRequest();
    bool ContinueUpload();
    bool RetryRefusedUpload();
    MojErr UpdateFolderUpsyncRevResponse(MojObject& response, MojErr errCode);
    // Report the results to the client and complete. For the PIM classes this
    // runs only after the watermark is stored: the client may queue the next
    // window at once, and that command must not see this one's own writes as
    // local changes.
    void FinishSync();

    void ProcessSyncResponse();

    // db8 persistence, fired from ProcessSyncResponse before notifying the client
    // (see EasClient::SyncComplete's comment on why this lives here, not there).
    void SaveItemsToDatabase();
    MojErr PutItemsResponse(MojObject& response, MojErr errCode);
    MojErr MergeItemsResponse(MojObject& response, MojErr errCode);
    // The revisions a put or merge reply reports are this command's own writes.
    void NoteOwnRevs(MojObject& response, const std::vector<std::string>* newServerIds);
    // One of the writes SaveItemsToDatabase() issued has been answered.
    void WriteDone();
    // All of them have: send the next batch, or finish the sync.
    void AfterWrites();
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

    // Pending local changes to upload. Each entry carries what GenerateLocalChanges
    // needs: adds {clientId, dbObj}, changes {serverId, dbObj}, deletes {serverId}.
    std::vector<MojObject>  m_localAdds;
    std::vector<MojObject>  m_localChanges;
    std::vector<MojObject>  m_localDeletes;

    // The gathered changes not sent yet. m_local* above is the part that goes
    // in the request being built: at most m_uploadBatch items.
    std::vector<MojObject>  m_pendingAdds;
    std::vector<MojObject>  m_pendingChanges;
    std::vector<MojObject>  m_pendingDeletes;
    size_t                  m_uploadBatch;
    size_t                  m_uploadsSkipped;

    // PIM upsync state
    bool                m_localChangesGathered;   // gather runs once per command
    bool                m_upsyncEnabled;          // a watermark existed, so we gathered
    MojInt64            m_upsyncWatermark;         // folder lastUpsyncRev read at gather
    MojDbQuery::Page    m_localChangesPage;        // paging cursor for the gather
    MojInt64            m_maxGatheredRev;          // highest upsyncRev the gather saw
    MojInt64            m_maxStoredRev;            // highest upsyncRev found when finalizing
    bool                m_isDefaultFolder;         // the class's default folder (new rows go here)
    bool                m_upsyncEligible;          // a real PIM folder (not e.g. the RI cache)
    bool                m_folderInfoLoaded;        // folder record read (watermark, type)
    bool                m_supportedStored;         // folder record says <Supported> was sent
    bool                m_sentSupported;           // this command primed with <Supported>
    bool                m_completeDeferred;        // FinishSync() waits for the watermark
    bool                m_finished;                // FinishSync() ran
    bool                m_uploadUnacknowledged;    // empty reply to a request with local changes
    bool                m_gatherFailed;            // local changes could not be read
    bool                m_scopeOnly;               // no watermark yet: look the container up, gather nothing
    int                 m_writesPending;           // item writes not answered yet
    bool                m_waitingForWrites;        // AfterWrites() runs when they are
    // Revisions this command accounts for: what a row had when it was gathered
    // for upload, and what our own puts and merges gave it. A row changed since
    // the watermark with any other revision was changed by someone else.
    std::set<MojInt64>      m_ownRevs;
    std::set<std::string>   m_ownDeletedServerIds; // rows deleted on the server's word
    std::vector<std::string> m_putServerIds;       // ServerIds of the rows being created, in order
    MojInt64            m_newWatermark;            // highest revision, see ScanForOtherChanges()
    MojInt64            m_otherChangeRev;          // lowest revision that is not ours, or 0
    MojObject           m_otherChangedIds;         // rows changed by someone else while syncing
    MojObject           m_otherDeletedServerIds;   // ... and rows deleted
    std::vector<MojObject>      m_pendingIds;      // the same two lists, as the folder record
    std::vector<std::string>    m_pendingDeleteServerIds;  // had them at the start
    std::set<std::string>       m_gatheredIds;     // _ids filed for upload
    MojDbQuery::Page    m_scanPage;
    std::string         m_pendingFailureText;      // see FailAfterWriteResponse()
    // <ClientId> -> local _id, so a server <Responses><Add> can stamp ServerId back.
    std::map<std::string, MojObject>    m_clientIdToId;
    // <ClientId> -> ServerId parsed from the response's <Responses><Add>.
    std::map<std::string, std::string>  m_addResponses;
    // ClientIds of Adds the server answered with Status 7: it has the item already
    std::vector<std::string>            m_addConflicts;

    // Task list resolution (Tasks class only)
    MojObject           m_taskListId;        // undefined until resolved
    bool                m_taskListResolved;

    // Calendar resolution (Calendar class only)
    MojObject           m_calendarId;        // undefined until resolved
    bool                m_calendarResolved;

    // Dedup: resolved once per save; holds the existing serverId->_id mapping found
    // in this folder so matching upserts become merges instead of duplicate creates.
    bool                m_existingIdsResolved;
    bool                m_existingIdsComplete;     // the map holds every row of the collection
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
    MojDbClient::Signal::Slot<SyncCommand>  m_getWatermarkSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_getScopeSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_getMaxDeletedRevSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_failAfterWriteSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_getLocalChangesSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_stampServerIdsSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_dropResentAddsSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_getMaxUpsyncRevSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_updateUpsyncRevSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_scanSlot;
    MojDbClient::Signal::Slot<SyncCommand>  m_getPendingRowsSlot;
};

#endif /* SYNCCOMMAND_H_ */

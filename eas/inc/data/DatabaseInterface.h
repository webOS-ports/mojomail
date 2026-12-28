// @@@LICENSE
//
//      Copyright (c) 2024 WebOS Ports Project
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

#ifndef DATABASEINTERFACE_H
#define DATABASEINTERFACE_H

#include "db/MojDbServiceClient.h"
#include "db/MojDbQuery.h"
#include "core/MojObject.h"
#include <string>
#include <vector>

/**
 * DatabaseInterface - db8 persistence for EAS accounts/folders/policy/items.
 *
 * Thin wrapper around a real MojDbServiceClient (the actual db8 bus client,
 * unmodified real db8 header — this class does NOT reimplement any Mojo ABI, it
 * just calls through). Every method is async (Luna bus round trip), following the
 * db8 Signal/Slot convention used throughout this codebase family (see
 * mojomail-imap's MojoDatabase.cpp for the reference pattern): callers own a
 * MojDbClient::Signal::Slot<T> bound to a response handler and pass it as
 * Signal::SlotRef.
 *
 * Uses plain std::vector<MojObject> rather than MojObject::ObjectVec — our
 * from-scratch, ABI-correct compat/core/MojObject.h does not define ObjectVec
 * (that typedef belongs to openwebos/db8's differently-shaped MojObject, which is
 * NOT what the real 2011 libmojocore.so implements — see compat/core/MojObject.h's
 * header comment for the full story). MojDbServiceClient's put/get/del/merge take
 * a plain (const MojObject* begin, const MojObject* end) range, so a
 * std::vector<MojObject> works directly via vec.data()/vec.data()+vec.size().
 */
class DatabaseInterface
{
public:
    typedef MojDbClient::Signal Signal;

    DatabaseInterface(MojDbServiceClient& dbClient);
    virtual ~DatabaseInterface() {}

    // Account (kind com.palm.eas.account:1). SaveAccount upserts: EasAccount::
    // ToDatabase() includes _id once known, so put() acts as an update; the first
    // save (no _id yet) creates the record and db8 assigns one.
    virtual MojErr GetAccount(Signal::SlotRef slot, const MojObject& accountId);
    virtual MojErr SaveAccount(Signal::SlotRef slot, const MojObject& accountObj);

    // Account teardown: delete every record of kindId belonging to accountId. Used
    // by accountDeleted to purge the account's mail/folders/account record —
    // mojomail-eas owns these kinds, so the Accounts service cannot delete them.
    virtual MojErr DeleteByAccountId(Signal::SlotRef slot, const MojChar* kindId,
                                     const MojObject& accountId);

    // Delete every email whose folderId is in folderIds. com.palm.email.eas is
    // indexed by folderId (not accountId), so an account's mail must be purged per
    // folder, mirroring how it is synced and saved.
    virtual MojErr DeleteEmailsByFolderIds(Signal::SlotRef slot,
                                           const std::vector<MojObject>& folderIds);

    // Folders (kind com.palm.folder.eas:1)
    virtual MojErr SaveFolders(Signal::SlotRef slot, const std::vector<MojObject>& folders);
    // Load every folder belonging to accountId — used to repopulate a cold client's
    // in-memory folder working set after a restart (the folders are already in db;
    // an incremental FolderSync would return only changes, not the full list).
    virtual MojErr GetFolders(Signal::SlotRef slot, const MojObject& accountId);
    virtual MojErr DeleteFolderByServerId(Signal::SlotRef slot, const MojObject& accountId,
                                          const std::string& serverId);
    // Persist a folder's advanced syncKey (merge, so the folder's other fields
    // are preserved). Without this the key lives only in memory and every
    // restart re-primes the folder from scratch, re-downloading & duplicating
    // every item.
    virtual MojErr UpdateFolderSyncKey(Signal::SlotRef slot, const MojObject& folderId,
                                       const std::string& syncKey);

    // Security policy (kind com.palm.securitypolicy.eas:1)
    virtual MojErr SavePolicy(Signal::SlotRef slot, const MojObject& policyObj);

    // Task list (kind com.palm.tasklist.eas:1). EAS tasks (com.palm.task:1)
    // require a taskListId; SyncCommand find-or-creates the account's single
    // EAS task list via this query (the kind indexes accountId).
    virtual MojErr GetTaskList(Signal::SlotRef slot, const MojObject& accountId);

    // Calendar (kind com.palm.calendar.eas:1). EAS events (com.palm.calendarevent:1)
    // need a calendarId pointing at a com.palm.calendar record, or the Calendar app
    // shows neither a calendar nor its events; SyncCommand find-or-creates the
    // account's single EAS calendar via this query (the kind indexes accountId).
    virtual MojErr GetCalendar(Signal::SlotRef slot, const MojObject& accountId);

    // Items — emails/contacts/calendar events/tasks, kind already set on each
    // object by the relevant adapter (EasEmailAdapter etc.) before being passed in.
    virtual MojErr PutItems(Signal::SlotRef slot, const std::vector<MojObject>& items);

    // Fetch a single record by its db8 _id (used by the mail-action commands to
    // resolve an emailId handed over the bus into its full db object / serverId).
    virtual MojErr GetById(Signal::SlotRef slot, const MojChar* kindId, const MojObject& id);

    // Fetch every record of kindId whose _id is in ids ("_id in [...]" — _id is
    // always indexed). Used to resolve a batch of emailIds to their serverIds for
    // Move/Delete.
    virtual MojErr GetItemsByIds(Signal::SlotRef slot, const MojChar* kindId,
                                 const std::vector<MojObject>& ids);

    // Delete every record of kindId whose _id is in ids. Used to drop the local
    // copy of messages after a successful server-side action (e.g. the outbox
    // draft after SendMail).
    virtual MojErr DeleteByIds(Signal::SlotRef slot, const MojChar* kindId,
                               const std::vector<MojObject>& ids);

    // One query, one async round trip for every delete in a sync batch — builds a
    // "serverId in [...]" query (MojDbQuery supports an array-valued OpEq for this;
    // see MojDbQuery::MatchOp::definesOrder()'s TypeArray check) rather than firing
    // one request per deleted item, which would need one Signal::Slot per item.
    virtual MojErr DeleteItemsByServerIds(Signal::SlotRef slot, const MojObject& folderId,
                                          const std::vector<std::string>& serverIds,
                                          const MojChar* kindId);

    // Dedup support: fetch {_id, serverId} for every record of kindId in one
    // collection, a page at a time (db8 caps a find at 500 rows), so SyncCommand
    // can map serverId->_id and route a re-synced Add/Change to MergeItems (update
    // in place) instead of a blind PutItems create. Scoped by a single indexed
    // property: "folderId" for email/calendar/contacts (the kinds index it), but
    // "taskListId" for com.palm.task:1, which indexes neither folderId nor serverId
    // (querying either there fails -3965 and silently disables dedup). Caller pages
    // with DatabaseAdapter::GetNextPage(response, page) until it returns false.
    virtual MojErr GetItemsByServerIds(Signal::SlotRef slot, const MojChar* scopeProp,
                                       const MojObject& scopeValue, const MojChar* kindId,
                                       const MojDbQuery::Page& page);

    // Merge (update-in-place) a batch of objects that each already carry an _id.
    // Unlike PutItems (create), merge preserves db fields not present in the object,
    // so a partial server <Change> (e.g. read-flag only) doesn't wipe body/subject.
    virtual MojErr MergeItems(Signal::SlotRef slot, const std::vector<MojObject>& items);

    // --- PIM upsync (device -> server) ---
    // Rows of kindId in one container whose user-editable content changed, or
    // that were deleted, since sinceRev. The scope is the property an app sets on
    // a row it creates: "calendarId" for events, "taskListId" for tasks,
    // "accountId" for contacts (a new row has no folderId or serverId yet).
    // revProp is the db8 revSet the kind declares over its content properties and
    // _del: "upsyncRev" for our event/contact kinds, "syncRev" for the
    // com.palm.task.eas kind core-apps ships. [scope, revProp] is an index of the
    // kind that includes deleted rows (tombstones keep their serverId), so the caller
    // can classify add / change / delete. Paged like GetItemsByServerIds.
    virtual MojErr GetLocalChanges(Signal::SlotRef slot, const MojChar* kindId,
                                   const MojChar* scopeProp, const MojObject& scopeValue,
                                   const MojChar* revProp,
                                   MojInt64 sinceRev, const MojDbQuery::Page& page);

    // The row of kindId in the container with the highest revProp among the live
    // rows, or with includeDeleted the first row of the index read backwards.
    // db8 keeps the deleted rows of an incDel index behind the live ones, so
    // that second form answers with the newest deleted row when there is one and
    // is no maximum over all rows; a caller that needs one asks both ways.
    virtual MojErr GetMaxUpsyncRev(Signal::SlotRef slot, const MojChar* kindId,
                                   const MojChar* scopeProp, const MojObject& scopeValue,
                                   const MojChar* revProp, bool includeDeleted);

    // Read one folder record (its "lastUpsyncRev" upload watermark, type, ...).
    virtual MojErr GetFolderById(Signal::SlotRef slot, const MojObject& folderId);

    // Persist the folder's upload watermark (merge, like UpdateFolderSyncKey).
    // supportedSent additionally records that the collection was primed with a
    // <Supported> list, so it is not primed again. pendingIds / pendingDeletes
    // (arrays: row _ids, ServerIds) replace the folder's list of changes that
    // are at or below the watermark and still have to be uploaded.
    virtual MojErr UpdateFolderUpsyncRev(Signal::SlotRef slot, const MojObject& folderId,
                                         MojInt64 upsyncRev, bool supportedSent,
                                         const MojObject& pendingIds,
                                         const MojObject& pendingDeletes);

protected:
    MojDbServiceClient& m_dbClient;
};

#endif

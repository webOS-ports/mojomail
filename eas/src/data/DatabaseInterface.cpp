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

#include "data/DatabaseInterface.h"
#include "db/MojDbQuery.h"

DatabaseInterface::DatabaseInterface(MojDbServiceClient& dbClient)
    : m_dbClient(dbClient)
{
}

MojErr DatabaseInterface::GetAccount(Signal::SlotRef slot, const MojObject& accountId)
{
    // com.palm.eas.account:1's own _id is internal to us; accountId (the generic
    // com.palm.account:1 reference passed in from Luna messages like
    // accountCreated) is a separate indexed field ("AccountChanges" index) — so
    // this is a query by that field, not a direct get-by-_id. Matches
    // mojomail-imap's MojoDatabase::GetAccount exactly.
    MojDbQuery query;
    MojErr err = query.from("com.palm.eas.account:1");
    MojErrCheck(err);
    err = query.where("accountId", MojDbQuery::OpEq, accountId);
    MojErrCheck(err);

    return m_dbClient.find(slot, query);
}

MojErr DatabaseInterface::SaveAccount(Signal::SlotRef slot, const MojObject& accountObj)
{
    // A record that exists is merged into. A put replaces the whole record,
    // and this one is not ours alone: the email app keeps the account's
    // settings in it (sync frequency and window, signature, notifications),
    // which a put of the fields this service knows wiped at every save.
    MojObject id;
    if (accountObj.get("_id", id)) {
        return m_dbClient.merge(slot, &accountObj, &accountObj + 1);
    }
    return m_dbClient.put(slot, &accountObj, &accountObj + 1);
}

MojErr DatabaseInterface::DeleteEmailsByFolderIds(Signal::SlotRef slot,
                                                  const std::vector<MojObject>& folderIds)
{
    if (folderIds.empty()) {
        return MojErrNone;
    }

    MojDbQuery query;
    MojErr err = query.from("com.palm.email.eas:1");
    MojErrCheck(err);

    MojObject folderIdArray(MojObject::TypeArray);
    for (size_t i = 0; i < folderIds.size(); ++i) {
        err = folderIdArray.push(folderIds[i]);
        MojErrCheck(err);
    }
    // folderId is the leading property of the email kind's indexes, so an
    // array-valued equality ("folderId in [...]") is index-backed.
    err = query.where("folderId", MojDbQuery::OpEq, folderIdArray);
    MojErrCheck(err);

    return m_dbClient.del(slot, query);
}

MojErr DatabaseInterface::GetFolders(Signal::SlotRef slot, const MojObject& accountId)
{
    MojDbQuery query;
    MojErr err = query.from("com.palm.folder.eas:1");
    MojErrCheck(err);
    err = query.where("accountId", MojDbQuery::OpEq, accountId);
    MojErrCheck(err);

    return m_dbClient.find(slot, query);
}

MojErr DatabaseInterface::UpdateFolderSyncKey(Signal::SlotRef slot, const MojObject& folderId,
                                              const std::string& syncKey)
{
    MojObject obj;
    MojErr err = obj.put("_id", folderId);
    MojErrCheck(err);
    err = obj.putString("syncKey", syncKey.c_str());
    MojErrCheck(err);

    // merge (not put) so the folder's serverId/type/displayName/etc. survive.
    return m_dbClient.merge(slot, &obj, &obj + 1);
}

MojErr DatabaseInterface::GetTaskList(Signal::SlotRef slot, const MojObject& accountId)
{
    MojDbQuery query;
    MojErr err = query.from("com.palm.tasklist.eas:1");
    MojErrCheck(err);
    err = query.where("accountId", MojDbQuery::OpEq, accountId);
    MojErrCheck(err);

    return m_dbClient.find(slot, query);
}

MojErr DatabaseInterface::GetCalendar(Signal::SlotRef slot, const MojObject& accountId)
{
    MojDbQuery query;
    MojErr err = query.from("com.palm.calendar.eas:1");
    MojErrCheck(err);
    err = query.where("accountId", MojDbQuery::OpEq, accountId);
    MojErrCheck(err);

    return m_dbClient.find(slot, query);
}

MojErr DatabaseInterface::DeleteByAccountId(Signal::SlotRef slot, const MojChar* kindId,
                                            const MojObject& accountId)
{
    MojDbQuery query;
    MojErr err = query.from(kindId);
    MojErrCheck(err);
    err = query.where("accountId", MojDbQuery::OpEq, accountId);
    MojErrCheck(err);

    return m_dbClient.del(slot, query);
}

MojErr DatabaseInterface::SaveFolders(Signal::SlotRef slot, const std::vector<MojObject>& folders)
{
    if (folders.empty()) {
        return MojErrNone;
    }
    return m_dbClient.put(slot, folders.data(), folders.data() + folders.size());
}

MojErr DatabaseInterface::DeleteFolderByServerId(Signal::SlotRef slot, const MojObject& accountId,
                                                 const std::string& serverId)
{
    MojDbQuery query;
    MojErr err = query.from("com.palm.folder.eas:1");
    MojErrCheck(err);
    err = query.where("accountId", MojDbQuery::OpEq, accountId);
    MojErrCheck(err);

    MojString serverIdStr;
    err = serverIdStr.assign(serverId.c_str());
    MojErrCheck(err);
    err = query.where("serverId", MojDbQuery::OpEq, MojObject(serverIdStr));
    MojErrCheck(err);

    return m_dbClient.del(slot, query);
}

MojErr DatabaseInterface::SavePolicy(Signal::SlotRef slot, const MojObject& policyObj)
{
    return m_dbClient.put(slot, &policyObj, &policyObj + 1);
}

MojErr DatabaseInterface::PutItems(Signal::SlotRef slot, const std::vector<MojObject>& items)
{
    if (items.empty()) {
        return MojErrNone;
    }
    return m_dbClient.put(slot, items.data(), items.data() + items.size());
}

MojErr DatabaseInterface::GetById(Signal::SlotRef slot, const MojChar* kindId,
                                  const MojObject& id)
{
    MojDbQuery query;
    MojErr err = query.from(kindId);
    MojErrCheck(err);
    err = query.where("_id", MojDbQuery::OpEq, id);
    MojErrCheck(err);

    return m_dbClient.find(slot, query);
}

MojErr DatabaseInterface::GetItemsByIds(Signal::SlotRef slot, const MojChar* kindId,
                                        const std::vector<MojObject>& ids)
{
    if (ids.empty()) {
        return MojErrNone;
    }

    MojDbQuery query;
    MojErr err = query.from(kindId);
    MojErrCheck(err);

    MojObject idArray(MojObject::TypeArray);
    for (size_t i = 0; i < ids.size(); ++i) {
        err = idArray.push(ids[i]);
        MojErrCheck(err);
    }
    err = query.where("_id", MojDbQuery::OpEq, idArray);
    MojErrCheck(err);

    return m_dbClient.find(slot, query);
}

MojErr DatabaseInterface::DeleteByIds(Signal::SlotRef slot, const MojChar* kindId,
                                      const std::vector<MojObject>& ids)
{
    if (ids.empty()) {
        return MojErrNone;
    }

    MojDbQuery query;
    MojErr err = query.from(kindId);
    MojErrCheck(err);

    MojObject idArray(MojObject::TypeArray);
    for (size_t i = 0; i < ids.size(); ++i) {
        err = idArray.push(ids[i]);
        MojErrCheck(err);
    }
    err = query.where("_id", MojDbQuery::OpEq, idArray);
    MojErrCheck(err);

    return m_dbClient.del(slot, query);
}

MojErr DatabaseInterface::DeleteItemsByServerIds(Signal::SlotRef slot, const MojObject& folderId,
                                                 const std::vector<std::string>& serverIds,
                                                 const MojChar* kindId)
{
    MojDbQuery query;
    MojErr err = query.from(kindId);
    MojErrCheck(err);
    err = query.where("folderId", MojDbQuery::OpEq, folderId);
    MojErrCheck(err);

    MojObject serverIdArray(MojObject::TypeArray);
    for (size_t i = 0; i < serverIds.size(); ++i) {
        MojString s;
        err = s.assign(serverIds[i].c_str());
        MojErrCheck(err);
        err = serverIdArray.push(MojObject(s));
        MojErrCheck(err);
    }
    err = query.where("serverId", MojDbQuery::OpEq, serverIdArray);
    MojErrCheck(err);

    return m_dbClient.del(slot, query);
}

MojErr DatabaseInterface::GetItemsByServerIds(Signal::SlotRef slot, const MojChar* scopeProp,
                                              const MojObject& scopeValue, const MojChar* kindId,
                                              const MojDbQuery::Page& page)
{
    // Query by a single indexed property (scopeProp): "folderId" for
    // email/calendar/contacts, "taskListId" for tasks. A compound {scope EQ +
    // serverId IN[...]} clause, or a serverId-only clause, has no matching index
    // on these kinds and fails -3965 (MojErrDbNoIndexForQuery), which would
    // silently disable dedup. The caller pages the whole collection via
    // DatabaseAdapter::GetNextPage().
    MojDbQuery query;
    MojErr err = query.from(kindId);
    MojErrCheck(err);
    err = query.where(scopeProp, MojDbQuery::OpEq, scopeValue);
    MojErrCheck(err);

    // Only need the mapping serverId -> _id to stamp existing ids onto upserts.
    err = query.select("_id");
    MojErrCheck(err);
    err = query.select("serverId");
    MojErrCheck(err);

    query.limit(500);   // db8's max page size; GetNextPage walks the rest
    query.page(page);

    return m_dbClient.find(slot, query);
}

MojErr DatabaseInterface::MergeItems(Signal::SlotRef slot, const std::vector<MojObject>& items)
{
    if (items.empty()) {
        return MojErrNone;
    }
    return m_dbClient.merge(slot, items.data(), items.data() + items.size());
}

MojErr DatabaseInterface::GetLocalChanges(Signal::SlotRef slot, const MojChar* kindId,
                                          const MojChar* scopeProp, const MojObject& scopeValue,
                                          const MojChar* revProp,
                                          MojInt64 sinceRev, const MojDbQuery::Page& page)
{
    // {scope EQ, revProp GT} is served by an index of each PIM kind that is
    // declared incDel, so tombstones are in it. revProp names a revSet over
    // the kind's content properties plus _del, so it moves on a local edit and on
    // a delete, but not when we stamp bookkeeping (serverId, folderId, ...).
    MojDbQuery query;
    MojErr err = query.from(kindId);
    MojErrCheck(err);
    err = query.where(scopeProp, MojDbQuery::OpEq, scopeValue);
    MojErrCheck(err);
    err = query.where(revProp, MojDbQuery::OpGreaterThan, sinceRev);
    MojErrCheck(err);
    err = query.includeDeleted();
    MojErrCheck(err);

    query.limit(500);   // db8's max page size; the caller pages the rest
    query.page(page);

    return m_dbClient.find(slot, query);
}

MojErr DatabaseInterface::GetMaxUpsyncRev(Signal::SlotRef slot, const MojChar* kindId,
                                          const MojChar* scopeProp, const MojObject& scopeValue,
                                          const MojChar* revProp, bool includeDeleted)
{
    MojDbQuery query;
    MojErr err = query.from(kindId);
    MojErrCheck(err);
    err = query.where(scopeProp, MojDbQuery::OpEq, scopeValue);
    MojErrCheck(err);
    // A range on revProp rather than order(revProp): db8 rejects an explicit
    // order here ("query order not compatible with where clause"), while the
    // range walks the same [scope, revProp] index, descending.
    err = query.where(revProp, MojDbQuery::OpGreaterThan, (MojInt64)0);
    MojErrCheck(err);
    if (includeDeleted) {
        err = query.includeDeleted();
        MojErrCheck(err);
    }
    err = query.select(revProp);
    MojErrCheck(err);
    query.desc(true);
    query.limit(1);

    return m_dbClient.find(slot, query);
}

MojErr DatabaseInterface::GetFolderById(Signal::SlotRef slot, const MojObject& folderId)
{
    return GetById(slot, "com.palm.folder.eas:1", folderId);
}

MojErr DatabaseInterface::UpdateFolderUpsyncRev(Signal::SlotRef slot, const MojObject& folderId,
                                                MojInt64 upsyncRev, bool supportedSent,
                                                const MojObject& pendingIds,
                                                const MojObject& pendingDeletes)
{
    MojObject obj;
    MojErr err = obj.put("_id", folderId);
    MojErrCheck(err);
    err = obj.put("lastUpsyncRev", upsyncRev);
    MojErrCheck(err);
    if (supportedSent) {
        err = obj.put("supportedSent", true);
        MojErrCheck(err);
    }
    // Always written, also when empty: a merge replaces an array as a whole.
    err = obj.put("upsyncPendingIds", pendingIds);
    MojErrCheck(err);
    err = obj.put("upsyncPendingDeletes", pendingDeletes);
    MojErrCheck(err);

    // merge (not put) so the folder's other properties survive.
    return m_dbClient.merge(slot, &obj, &obj + 1);
}

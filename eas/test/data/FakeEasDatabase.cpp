// @@@LICENSE
//
//      Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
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

#include "data/FakeEasDatabase.h"
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace {

const char* const kFolderKind = "com.palm.folder.eas:1";

MojObject Str(const std::string& s)
{
	MojString str;
	(void) str.assign(s.c_str());
	return MojObject(str);
}

std::string KindOf(const MojObject& row)
{
	MojString kind;
	bool found = false;
	if (row.get("_kind", kind, found) != MojErrNone || !found) {
		return std::string();
	}
	return std::string(kind.data());
}

bool IsDeleted(const MojObject& row)
{
	bool deleted = false;
	return row.get("_del", deleted) && deleted;
}

bool PropEquals(const MojObject& row, const std::string& prop, const MojObject& value)
{
	MojObject have;
	return row.get(prop.c_str(), have) && have == value;
}

// Whether a and b differ in prop: one has it and the other does not, or the
// values differ.
bool PropDiffers(const MojObject& a, const MojObject& b, const std::string& prop)
{
	MojObject va, vb;
	const bool ha = a.get(prop.c_str(), va);
	const bool hb = b.get(prop.c_str(), vb);
	return ha != hb || (ha && va != vb);
}

MojObject Array(const std::vector<MojObject>& items)
{
	MojObject array(MojObject::TypeArray);
	for (size_t i = 0; i < items.size(); ++i) {
		(void) array.push(items[i]);
	}
	return array;
}

// Keep only the selected properties of a row, as a query's "select" does.
MojObject Project(const MojObject& row, const char* a, const char* b = NULL)
{
	MojObject out(MojObject::TypeObject);
	MojObject value;
	if (row.get(a, value)) {
		(void) out.put(a, value);
	}
	if (b && row.get(b, value)) {
		(void) out.put(b, value);
	}
	return out;
}

}  // namespace

FakeEasDatabaseClient::FakeEasDatabaseClient()
: m_unusedClient(&m_unusedService)
{
}

// One queued call: the slot to answer and what to do to the store first.
class FakeEasDatabase::Reply : public MojSignalHandler
{
public:
	Reply(const char* method, Signal::SlotRef slot, const Operation& op)
	: m_method(method), m_slot(&slot), m_op(op), m_signal(this)
	{
		m_signal.connect(slot);
	}

	bool Holds(const MojSlotBase* slot) const { return m_slot == slot && m_signal.connected(); }

	std::string		m_method;
	MojSlotBase*	m_slot;
	Operation		m_op;
	Signal			m_signal;
};

FakeEasDatabase::FakeEasDatabase()
: DatabaseInterface(m_unusedClient),
  m_rev(100),
  m_nextId(1),
  m_pageLimit(500),
  m_doubleConnects(0)
{
}

FakeEasDatabase::~FakeEasDatabase()
{
}

FakeEasDatabase::RevSetMap FakeEasDatabase::RevSets(const std::string& kind)
{
	// As eas/files/db8/kinds/ declares them; com.palm.task.eas is the kind the
	// Tasks app ships (core-apps, com.palm.app.tasks/configuration/db/kinds).
	RevSetMap sets;
	const char* name = NULL;
	const char* props = "";
	if (kind == "com.palm.calendarevent.eas:1") {
		name = "upsyncRev";
		props = "_del subject location dtstart dtend allDay note alarm";
	} else if (kind == "com.palm.contact.eas:1") {
		name = "upsyncRev";
		props = "_del name nickname phoneNumbers emails addresses note organizations";
	} else if (kind == "com.palm.eas.account:1") {
		name = "EasConfigRev";
		props = "syncFrequencyMins syncWindowDays username domain serverUrl deviceId deviceType "
				"protocolVersion policyKey calendarEnabled contactsEnabled tasksEnabled";
	} else if (kind == "com.palm.task.eas:1") {
		name = "syncRev";
		props = "categories completed dueDate isReminderSet notes priority sensitivity "
				"subject taskListId _del";
	}
	if (name) {
		std::vector<std::string>& list = sets[name];
		std::string all(props);
		size_t start = 0;
		while (start < all.size()) {
			size_t end = all.find(' ', start);
			if (end == std::string::npos) {
				end = all.size();
			}
			list.push_back(all.substr(start, end - start));
			start = end + 1;
		}
	}
	return sets;
}

int FakeEasDatabase::Find(const MojObject& id) const
{
	for (size_t i = 0; i < m_rows.size(); ++i) {
		if (PropEquals(m_rows[i], "_id", id)) {
			return static_cast<int>(i);
		}
	}
	return -1;
}

MojObject FakeEasDatabase::Write(const MojObject& obj, bool merge, bool& foundOut)
{
	MojObject id;
	const bool hasId = obj.get("_id", id);
	const int index = hasId ? Find(id) : -1;
	foundOut = index >= 0;
	if (merge && index < 0) {
		return MojObject();
	}

	MojObject row;
	MojObject old;
	if (index >= 0) {
		old = m_rows[static_cast<size_t>(index)];
	}
	if (merge) {
		// Top-level properties replace the stored ones; db8 goes on into nested
		// objects, which nothing here needs.
		row = old;
		for (MojObject::ConstIterator it = obj.begin(); it != obj.end(); ++it) {
			(void) row.put(it.key(), it.value());
		}
	} else {
		row = obj;
		if (!hasId) {
			char buf[32];
			snprintf(buf, sizeof(buf), "row-%lld", static_cast<long long>(m_nextId++));
			id = Str(buf);
			(void) row.put("_id", id);
		}
	}

	const MojInt64 rev = ++m_rev;
	(void) row.putInt("_rev", rev);

	const RevSetMap sets = RevSets(KindOf(row));
	for (RevSetMap::const_iterator it = sets.begin(); it != sets.end(); ++it) {
		bool changed = index < 0;
		for (size_t i = 0; !changed && i < it->second.size(); ++i) {
			changed = PropDiffers(old, row, it->second[i]);
		}
		MojObject kept;
		if (changed) {
			(void) row.putInt(it->first.c_str(), rev);
		} else if (old.get(it->first.c_str(), kept)) {
			(void) row.put(it->first.c_str(), kept);
		}
	}

	if (index >= 0) {
		m_rows[static_cast<size_t>(index)] = row;
	} else {
		m_rows.push_back(row);
	}
	return id;
}

void FakeEasDatabase::MarkDeleted(size_t index)
{
	MojObject& row = m_rows[index];
	if (IsDeleted(row)) {
		return;
	}
	const MojInt64 rev = ++m_rev;
	(void) row.putBool("_del", true);
	(void) row.putInt("_rev", rev);
	const RevSetMap sets = RevSets(KindOf(row));
	for (RevSetMap::const_iterator it = sets.begin(); it != sets.end(); ++it) {
		if (std::find(it->second.begin(), it->second.end(), "_del") != it->second.end()) {
			(void) row.putInt(it->first.c_str(), rev);
		}
	}
}

MojObject FakeEasDatabase::Put(const MojObject& obj)
{
	bool found = false;
	return Write(obj, false, found);
}

MojObject FakeEasDatabase::Put(const char* json)
{
	MojObject obj;
	EXPECT_EQ(MojErrNone, obj.fromJson(json)) << json;
	return Put(obj);
}

void FakeEasDatabase::Merge(const MojObject& id, const char* json)
{
	MojObject obj;
	EXPECT_EQ(MojErrNone, obj.fromJson(json)) << json;
	(void) obj.put("_id", id);
	bool found = false;
	(void) Write(obj, true, found);
	EXPECT_TRUE(found) << "no row to merge into";
}

void FakeEasDatabase::Delete(const MojObject& id)
{
	const int index = Find(id);
	ASSERT_GE(index, 0) << "no row to delete";
	MarkDeleted(static_cast<size_t>(index));
}

bool FakeEasDatabase::Get(const MojObject& id, MojObject& rowOut) const
{
	const int index = Find(id);
	if (index < 0) {
		return false;
	}
	rowOut = m_rows[static_cast<size_t>(index)];
	return true;
}

MojObject FakeEasDatabase::Row(const MojObject& id) const
{
	MojObject row;
	EXPECT_TRUE(Get(id, row)) << "no such row";
	return row;
}

std::vector<MojObject> FakeEasDatabase::Rows(const char* kind, bool includeDeleted) const
{
	return Select(kind, Match(), includeDeleted);
}

MojInt64 FakeEasDatabase::Int(const MojObject& id, const char* prop) const
{
	MojInt64 value = -1;
	MojObject row;
	if (Get(id, row)) {
		(void) row.get(prop, value);
	}
	return value;
}

std::string FakeEasDatabase::String(const MojObject& id, const char* prop) const
{
	MojObject row;
	MojString value;
	bool found = false;
	if (!Get(id, row) || row.get(prop, value, found) != MojErrNone || !found) {
		return std::string();
	}
	return std::string(value.data());
}

bool FakeEasDatabase::Has(const MojObject& id, const char* prop) const
{
	MojObject row;
	return Get(id, row) && row.contains(prop);
}

MojInt64 FakeEasDatabase::MaxOf(const char* kind, const char* prop) const
{
	MojInt64 max = 0;
	const std::vector<MojObject> rows = Rows(kind, true);
	for (size_t i = 0; i < rows.size(); ++i) {
		MojInt64 value = 0;
		if (rows[i].get(prop, value) && value > max) {
			max = value;
		}
	}
	return max;
}

bool FakeEasDatabase::Pump()
{
	if (m_queue.empty()) {
		return false;
	}
	m_current = m_queue.front();
	m_queue.pop_front();

	MojObject response(MojObject::TypeObject);
	MojErr err = MojErrNone;
	std::map<std::string, MojErr>::iterator fail = m_failNext.find(m_current->m_method);
	if (fail != m_failNext.end()) {
		err = fail->second;
		m_failNext.erase(fail);
		(void) response.putBool("returnValue", false);
		(void) response.putInt("errorCode", err);
		(void) response.putString("errorText", "injected failure");
	} else {
		err = m_current->m_op(response);
		(void) response.putBool("returnValue", err == MojErrNone);
		if (err != MojErrNone) {
			(void) response.putInt("errorCode", err);
		}
	}

	// call(), not fire(): the slot stays connected while its handler runs, as
	// it does under MojServiceRequest::dispatchReply(). It is released when
	// the request goes, here with m_current.
	(void) m_current->m_signal.call(response, err);
	m_current.reset();
	return true;
}

int FakeEasDatabase::RunUntilIdle()
{
	int answered = 0;
	while (Pump()) {
		++answered;
		if (answered > 100000) {
			ADD_FAILURE() << "the database never goes idle";
			break;
		}
	}
	return answered;
}

void FakeEasDatabase::DropPending()
{
	// A caller's slot is let go with its request, and that can be what kept
	// the caller alive: take the queue out first, so that nothing a caller
	// does on its way out finds it half cleared.
	std::deque<MojRefCountedPtr<Reply> > dropped;
	dropped.swap(m_queue);
	dropped.clear();
	m_current.reset();
}

void FakeEasDatabase::FailNext(const std::string& method, MojErr err)
{
	m_failNext[method] = err;
}

void FakeEasDatabase::RefuseNext(const std::string& method, MojErr err)
{
	m_refuseNext[method] = err;
}

size_t FakeEasDatabase::CallCount(const std::string& method) const
{
	size_t count = 0;
	for (size_t i = 0; i < m_calls.size(); ++i) {
		if (m_calls[i].method == method) {
			++count;
		}
	}
	return count;
}

MojObject FakeEasDatabase::CallArgs(const std::string& method, size_t n) const
{
	for (size_t i = 0; i < m_calls.size(); ++i) {
		if (m_calls[i].method == method && n-- == 0) {
			return m_calls[i].args;
		}
	}
	ADD_FAILURE() << "no such call of " << method;
	return MojObject();
}

MojErr FakeEasDatabase::Queue(const char* method, const MojObject& args, Signal::SlotRef slot,
							  const Operation& op)
{
	Call call;
	call.method = method;
	call.args = args;
	m_calls.push_back(call);

	std::map<std::string, MojErr>::iterator refuse = m_refuseNext.find(method);
	if (refuse != m_refuseNext.end()) {
		const MojErr err = refuse->second;
		m_refuseNext.erase(refuse);
		return err;
	}

	const MojSlotBase* slotBase = &slot;
	bool connected = m_current.get() && m_current->Holds(slotBase);
	for (size_t i = 0; !connected && i < m_queue.size(); ++i) {
		connected = m_queue[i]->Holds(slotBase);
	}
	if (connected) {
		// db8 would link the slot into a second signal's list and corrupt both.
		++m_doubleConnects;
		ADD_FAILURE() << method << ": the slot is still connected to an earlier request";
		return MojErrNone;
	}

	m_queue.push_back(MojRefCountedPtr<Reply>(new Reply(method, slot, op)));
	return MojErrNone;
}

std::vector<MojObject> FakeEasDatabase::Select(const char* kind, const Match& match,
											   bool includeDeleted) const
{
	std::vector<MojObject> out;
	for (size_t i = 0; i < m_rows.size(); ++i) {
		const MojObject& row = m_rows[i];
		if (KindOf(row) != kind || (!includeDeleted && IsDeleted(row))) {
			continue;
		}
		if (!match || match(row)) {
			out.push_back(row);
		}
	}
	return out;
}

MojErr FakeEasDatabase::FindReply(const std::vector<MojObject>& rows, const MojDbQuery::Page& page,
								  MojObject& response) const
{
	// The page key db8 hands out is opaque to its caller; ours is the offset.
	size_t offset = 0;
	if (!page.empty()) {
		const std::string key(reinterpret_cast<const char*>(page.key().data()), page.key().size());
		offset = static_cast<size_t>(strtoul(key.c_str(), NULL, 10));
	}

	MojObject results(MojObject::TypeArray);
	size_t i = offset;
	for (; i < rows.size() && i - offset < m_pageLimit; ++i) {
		(void) results.push(rows[i]);
	}
	(void) response.put("results", results);

	if (i < rows.size()) {
		char buf[32];
		snprintf(buf, sizeof(buf), "%lu", static_cast<unsigned long>(i));
		MojDbQuery::Page next;
		(void) next.key().assign(reinterpret_cast<const MojByte*>(buf), strlen(buf));
		MojObject nextObj;
		(void) next.toObject(nextObj);
		(void) response.put("next", nextObj);
	}
	return MojErrNone;
}

MojErr FakeEasDatabase::DeleteWhere(const char* kind, const Match& match, MojObject& response)
{
	MojInt64 count = 0;
	for (size_t i = 0; i < m_rows.size(); ++i) {
		if (KindOf(m_rows[i]) == kind && !IsDeleted(m_rows[i]) && match(m_rows[i])) {
			MarkDeleted(i);
			++count;
		}
	}
	(void) response.putInt("count", count);
	return MojErrNone;
}

MojErr FakeEasDatabase::WriteReply(const std::vector<MojObject>& items, bool merge,
								   MojObject& response)
{
	if (merge) {
		// One transaction: a row that is not there fails all of it.
		for (size_t i = 0; i < items.size(); ++i) {
			MojObject id;
			if (!items[i].get("_id", id) || Find(id) < 0) {
				return MojErrDbObjectNotFound;
			}
		}
	}
	MojObject results(MojObject::TypeArray);
	for (size_t i = 0; i < items.size(); ++i) {
		bool found = false;
		const MojObject id = Write(items[i], merge, found);
		MojObject result(MojObject::TypeObject);
		(void) result.put("id", id);
		(void) result.putInt("rev", m_rev);
		(void) results.push(result);
	}
	(void) response.put("results", results);
	return MojErrNone;
}

// ---------------------------------------------------------------------------
// DatabaseInterface
// ---------------------------------------------------------------------------

MojErr FakeEasDatabase::GetAccount(Signal::SlotRef slot, const MojObject& accountId)
{
	MojObject args;
	(void) args.put("accountId", accountId);
	return Queue("GetAccount", args, slot, [this, accountId](MojObject& response) {
		return FindReply(Select("com.palm.eas.account:1", [accountId](const MojObject& row) {
			return PropEquals(row, "accountId", accountId);
		}, false), MojDbQuery::Page(), response);
	});
}

MojErr FakeEasDatabase::SaveAccount(Signal::SlotRef slot, const MojObject& accountObj)
{
	const std::vector<MojObject> items(1, accountObj);
	// As DatabaseInterface: a record that has its _id is merged into.
	MojObject id;
	const bool merge = accountObj.get("_id", id);
	return Queue("SaveAccount", accountObj, slot, [this, items, merge](MojObject& response) {
		return WriteReply(items, merge, response);
	});
}

MojErr FakeEasDatabase::DeleteByAccountId(Signal::SlotRef slot, const MojChar* kindId,
										  const MojObject& accountId)
{
	MojObject args;
	(void) args.putString("kind", kindId);
	(void) args.put("accountId", accountId);
	const std::string kind(kindId);
	return Queue("DeleteByAccountId", args, slot, [this, kind, accountId](MojObject& response) {
		return DeleteWhere(kind.c_str(), [accountId](const MojObject& row) {
			return PropEquals(row, "accountId", accountId);
		}, response);
	});
}

MojErr FakeEasDatabase::DeleteEmailsByFolderIds(Signal::SlotRef slot,
												const std::vector<MojObject>& folderIds)
{
	MojObject args;
	(void) args.put("folderIds", Array(folderIds));
	return Queue("DeleteEmailsByFolderIds", args, slot, [this, folderIds](MojObject& response) {
		return DeleteWhere("com.palm.email.eas:1", [folderIds](const MojObject& row) {
			for (size_t i = 0; i < folderIds.size(); ++i) {
				if (PropEquals(row, "folderId", folderIds[i])) {
					return true;
				}
			}
			return false;
		}, response);
	});
}

MojErr FakeEasDatabase::SaveFolders(Signal::SlotRef slot, const std::vector<MojObject>& folders)
{
	MojObject args;
	(void) args.put("folders", Array(folders));
	return Queue("SaveFolders", args, slot, [this, folders](MojObject& response) {
		return WriteReply(folders, false, response);
	});
}

MojErr FakeEasDatabase::GetFolders(Signal::SlotRef slot, const MojObject& accountId)
{
	MojObject args;
	(void) args.put("accountId", accountId);
	return Queue("GetFolders", args, slot, [this, accountId](MojObject& response) {
		return FindReply(Select(kFolderKind, [accountId](const MojObject& row) {
			return PropEquals(row, "accountId", accountId);
		}, false), MojDbQuery::Page(), response);
	});
}

MojErr FakeEasDatabase::DeleteFolderByServerId(Signal::SlotRef slot, const MojObject& accountId,
											   const std::string& serverId)
{
	MojObject args;
	(void) args.put("accountId", accountId);
	(void) args.put("serverId", Str(serverId));
	return Queue("DeleteFolderByServerId", args, slot, [this, accountId, serverId](MojObject& response) {
		return DeleteWhere(kFolderKind, [accountId, serverId](const MojObject& row) {
			return PropEquals(row, "accountId", accountId) && PropEquals(row, "serverId", Str(serverId));
		}, response);
	});
}

MojErr FakeEasDatabase::UpdateFolderSyncKey(Signal::SlotRef slot, const MojObject& folderId,
											const std::string& syncKey)
{
	MojObject obj;
	(void) obj.put("_id", folderId);
	(void) obj.put("syncKey", Str(syncKey));
	const std::vector<MojObject> items(1, obj);
	return Queue("UpdateFolderSyncKey", obj, slot, [this, items](MojObject& response) {
		return WriteReply(items, true, response);
	});
}

MojErr FakeEasDatabase::SavePolicy(Signal::SlotRef slot, const MojObject& policyObj)
{
	const std::vector<MojObject> items(1, policyObj);
	return Queue("SavePolicy", policyObj, slot, [this, items](MojObject& response) {
		return WriteReply(items, false, response);
	});
}

MojErr FakeEasDatabase::GetTaskList(Signal::SlotRef slot, const MojObject& accountId)
{
	MojObject args;
	(void) args.put("accountId", accountId);
	return Queue("GetTaskList", args, slot, [this, accountId](MojObject& response) {
		return FindReply(Select("com.palm.tasklist.eas:1", [accountId](const MojObject& row) {
			return PropEquals(row, "accountId", accountId);
		}, false), MojDbQuery::Page(), response);
	});
}

MojErr FakeEasDatabase::GetCalendar(Signal::SlotRef slot, const MojObject& accountId)
{
	MojObject args;
	(void) args.put("accountId", accountId);
	return Queue("GetCalendar", args, slot, [this, accountId](MojObject& response) {
		return FindReply(Select("com.palm.calendar.eas:1", [accountId](const MojObject& row) {
			return PropEquals(row, "accountId", accountId);
		}, false), MojDbQuery::Page(), response);
	});
}

MojErr FakeEasDatabase::PutItems(Signal::SlotRef slot, const std::vector<MojObject>& items)
{
	if (items.empty()) {
		return MojErrNone;	// as the real one: no request, no reply
	}
	MojObject args;
	(void) args.put("items", Array(items));
	return Queue("PutItems", args, slot, [this, items](MojObject& response) {
		return WriteReply(items, false, response);
	});
}

MojErr FakeEasDatabase::GetById(Signal::SlotRef slot, const MojChar* kindId, const MojObject& id)
{
	MojObject args;
	(void) args.putString("kind", kindId);
	(void) args.put("id", id);
	const std::string kind(kindId);
	return Queue("GetById", args, slot, [this, kind, id](MojObject& response) {
		return FindReply(Select(kind.c_str(), [id](const MojObject& row) {
			return PropEquals(row, "_id", id);
		}, false), MojDbQuery::Page(), response);
	});
}

MojErr FakeEasDatabase::GetItemsByIds(Signal::SlotRef slot, const MojChar* kindId,
									  const std::vector<MojObject>& ids)
{
	if (ids.empty()) {
		return MojErrNone;
	}
	MojObject args;
	(void) args.putString("kind", kindId);
	(void) args.put("ids", Array(ids));
	const std::string kind(kindId);
	return Queue("GetItemsByIds", args, slot, [this, kind, ids](MojObject& response) {
		return FindReply(Select(kind.c_str(), [ids](const MojObject& row) {
			for (size_t i = 0; i < ids.size(); ++i) {
				if (PropEquals(row, "_id", ids[i])) {
					return true;
				}
			}
			return false;
		}, false), MojDbQuery::Page(), response);
	});
}

MojErr FakeEasDatabase::DeleteByIds(Signal::SlotRef slot, const MojChar* kindId,
									const std::vector<MojObject>& ids)
{
	if (ids.empty()) {
		return MojErrNone;
	}
	MojObject args;
	(void) args.putString("kind", kindId);
	(void) args.put("ids", Array(ids));
	const std::string kind(kindId);
	return Queue("DeleteByIds", args, slot, [this, kind, ids](MojObject& response) {
		return DeleteWhere(kind.c_str(), [ids](const MojObject& row) {
			for (size_t i = 0; i < ids.size(); ++i) {
				if (PropEquals(row, "_id", ids[i])) {
					return true;
				}
			}
			return false;
		}, response);
	});
}

MojErr FakeEasDatabase::DeleteItemsByServerIds(Signal::SlotRef slot, const MojObject& folderId,
											   const std::vector<std::string>& serverIds,
											   const MojChar* kindId)
{
	MojObject serverIdArray(MojObject::TypeArray);
	for (size_t i = 0; i < serverIds.size(); ++i) {
		(void) serverIdArray.push(Str(serverIds[i]));
	}
	MojObject args;
	(void) args.putString("kind", kindId);
	(void) args.put("folderId", folderId);
	(void) args.put("serverIds", serverIdArray);
	const std::string kind(kindId);
	return Queue("DeleteItemsByServerIds", args, slot, [this, kind, folderId, serverIds](MojObject& response) {
		return DeleteWhere(kind.c_str(), [folderId, serverIds](const MojObject& row) {
			if (!PropEquals(row, "folderId", folderId)) {
				return false;
			}
			for (size_t i = 0; i < serverIds.size(); ++i) {
				if (PropEquals(row, "serverId", Str(serverIds[i]))) {
					return true;
				}
			}
			return false;
		}, response);
	});
}

MojErr FakeEasDatabase::GetItemsByServerIds(Signal::SlotRef slot, const MojChar* scopeProp,
											const MojObject& scopeValue, const MojChar* kindId,
											const MojDbQuery::Page& page)
{
	MojObject args;
	(void) args.putString("kind", kindId);
	(void) args.putString("scopeProp", scopeProp);
	(void) args.put("scopeValue", scopeValue);
	(void) args.putBool("firstPage", page.empty());
	const std::string kind(kindId);
	const std::string scope(scopeProp);
	return Queue("GetItemsByServerIds", args, slot, [this, kind, scope, scopeValue, page](MojObject& response) {
		std::vector<MojObject> rows = Select(kind.c_str(), [scope, scopeValue](const MojObject& row) {
			return PropEquals(row, scope, scopeValue);
		}, false);
		for (size_t i = 0; i < rows.size(); ++i) {
			rows[i] = Project(rows[i], "_id", "serverId");
		}
		return FindReply(rows, page, response);
	});
}

MojErr FakeEasDatabase::MergeItems(Signal::SlotRef slot, const std::vector<MojObject>& items)
{
	if (items.empty()) {
		return MojErrNone;
	}
	MojObject args;
	(void) args.put("items", Array(items));
	return Queue("MergeItems", args, slot, [this, items](MojObject& response) {
		return WriteReply(items, true, response);
	});
}

MojErr FakeEasDatabase::GetLocalChanges(Signal::SlotRef slot, const MojChar* kindId,
										const MojChar* scopeProp, const MojObject& scopeValue,
										const MojChar* revProp,
										MojInt64 sinceRev, const MojDbQuery::Page& page)
{
	MojObject args;
	(void) args.putString("kind", kindId);
	(void) args.putString("scopeProp", scopeProp);
	(void) args.put("scopeValue", scopeValue);
	(void) args.putString("revProp", revProp);
	(void) args.putInt("sinceRev", sinceRev);
	(void) args.putBool("firstPage", page.empty());
	const std::string kind(kindId);
	const std::string scope(scopeProp);
	const std::string rev(revProp);
	return Queue("GetLocalChanges", args, slot,
				 [this, kind, scope, scopeValue, rev, sinceRev, page](MojObject& response) {
		std::vector<MojObject> rows = Select(kind.c_str(), [scope, scopeValue, rev, sinceRev](const MojObject& row) {
			MojInt64 value = 0;
			return PropEquals(row, scope, scopeValue) && row.get(rev.c_str(), value) && value > sinceRev;
		}, true);
		// The [scope, revProp] index, read forwards: by revision, the deleted
		// rows behind the live ones.
		std::stable_sort(rows.begin(), rows.end(), [rev](const MojObject& a, const MojObject& b) {
			const bool da = IsDeleted(a), db = IsDeleted(b);
			if (da != db) {
				return db;
			}
			MojInt64 ra = 0, rb = 0;
			(void) a.get(rev.c_str(), ra);
			(void) b.get(rev.c_str(), rb);
			return ra < rb;
		});
		return FindReply(rows, page, response);
	});
}

MojErr FakeEasDatabase::GetMaxUpsyncRev(Signal::SlotRef slot, const MojChar* kindId,
										const MojChar* scopeProp, const MojObject& scopeValue,
										const MojChar* revProp, bool includeDeleted)
{
	MojObject args;
	(void) args.putString("kind", kindId);
	(void) args.putString("scopeProp", scopeProp);
	(void) args.put("scopeValue", scopeValue);
	(void) args.putString("revProp", revProp);
	(void) args.putBool("includeDeleted", includeDeleted);
	const std::string kind(kindId);
	const std::string scope(scopeProp);
	const std::string rev(revProp);
	return Queue("GetMaxUpsyncRev", args, slot,
				 [this, kind, scope, scopeValue, rev, includeDeleted](MojObject& response) {
		const std::vector<MojObject> rows = Select(kind.c_str(), [scope, scopeValue, rev](const MojObject& row) {
			MojInt64 value = 0;
			return PropEquals(row, scope, scopeValue) && row.get(rev.c_str(), value) && value > 0;
		}, includeDeleted);
		// The same index read backwards, one row: the newest deleted row when
		// there is one (they sit behind the live rows), else the newest live.
		bool have = false;
		bool topDeleted = false;
		MojInt64 topRev = 0;
		for (size_t i = 0; i < rows.size(); ++i) {
			const bool deleted = IsDeleted(rows[i]);
			MojInt64 value = 0;
			(void) rows[i].get(rev.c_str(), value);
			if (!have || (deleted && !topDeleted) || (deleted == topDeleted && value > topRev)) {
				have = true;
				topDeleted = deleted;
				topRev = value;
			}
		}
		std::vector<MojObject> top;
		if (have) {
			MojObject only(MojObject::TypeObject);
			(void) only.putInt(rev.c_str(), topRev);
			top.push_back(only);
		}
		return FindReply(top, MojDbQuery::Page(), response);
	});
}

MojErr FakeEasDatabase::GetFolderById(Signal::SlotRef slot, const MojObject& folderId)
{
	MojObject args;
	(void) args.put("folderId", folderId);
	return Queue("GetFolderById", args, slot, [this, folderId](MojObject& response) {
		return FindReply(Select(kFolderKind, [folderId](const MojObject& row) {
			return PropEquals(row, "_id", folderId);
		}, false), MojDbQuery::Page(), response);
	});
}

MojErr FakeEasDatabase::UpdateFolderUpsyncRev(Signal::SlotRef slot, const MojObject& folderId,
											  MojInt64 upsyncRev, bool supportedSent,
											  const MojObject& pendingIds,
											  const MojObject& pendingDeletes)
{
	MojObject obj;
	(void) obj.put("_id", folderId);
	(void) obj.putInt("lastUpsyncRev", upsyncRev);
	if (supportedSent) {
		(void) obj.putBool("supportedSent", true);
	}
	(void) obj.put("upsyncPendingIds", pendingIds);
	(void) obj.put("upsyncPendingDeletes", pendingDeletes);
	const std::vector<MojObject> items(1, obj);
	return Queue("UpdateFolderUpsyncRev", obj, slot, [this, items](MojObject& response) {
		return WriteReply(items, true, response);
	});
}

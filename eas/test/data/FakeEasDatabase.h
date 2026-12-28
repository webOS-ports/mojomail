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

#ifndef FAKEEASDATABASE_H_
#define FAKEEASDATABASE_H_

#include "data/DatabaseInterface.h"
#include "data/RecordingDbService.h"
#include "core/MojObject.h"
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

// DatabaseInterface wants a MojDbServiceClient to hold; the fake never calls
// it. It has to exist before the base class is constructed.
struct FakeEasDatabaseClient
{
	FakeEasDatabaseClient();
	RecordingDbService m_unusedService;
	MojDbServiceClient m_unusedClient;
};

/**
 * An in-memory stand-in for db8 behind DatabaseInterface.
 *
 * A call is queued and returns; it is carried out and answered from Pump(),
 * in the order the calls were made, so a caller sees its reply after its own
 * stack has unwound, as on the bus. The reply is delivered the way
 * MojServiceRequest delivers it: with Signal::call(), so the slot is still
 * connected while its handler runs. Connecting a slot that is still connected
 * (db8 corrupts its slot list on that) is refused and reported as a test
 * failure.
 *
 * What it models of db8, because SyncCommand relies on it:
 *  - every write gives the row a new, higher _rev;
 *  - a delete keeps the row, with _del: true;
 *  - a kind's revSets: the revSet property takes the row's new _rev when one of
 *    the properties it is declared over changes (RevSets() has the table, which
 *    FakeEasDatabaseTest checks against the kind files);
 *  - a find leaves deleted rows out unless the query includes them;
 *  - an index with incDel keeps its deleted rows behind the live ones;
 *  - a find answers a page at a time ("next"), 500 rows unless SetPageLimit();
 *  - a merge onto an _id that does not exist fails as a whole.
 */
class FakeEasDatabase : private FakeEasDatabaseClient, public DatabaseInterface
{
public:
	struct Call
	{
		std::string	method;
		MojObject	args;
	};

	typedef std::map<std::string, std::vector<std::string> > RevSetMap;

	FakeEasDatabase();
	virtual ~FakeEasDatabase();

	// --- what a test does to the store directly (an app's write, or setup) ---
	// Put a new row, or replace the one with the same _id. Returns its _id.
	MojObject Put(const MojObject& obj);
	MojObject Put(const char* json);
	// Merge properties into the row with this _id, as an app's edit does.
	void Merge(const MojObject& id, const char* json);
	// Delete a row, as an app does: it stays, with _del.
	void Delete(const MojObject& id);

	// --- reading the store, deleted rows included ---
	bool Get(const MojObject& id, MojObject& rowOut) const;
	MojObject Row(const MojObject& id) const;
	std::vector<MojObject> Rows(const char* kind, bool includeDeleted = false) const;
	MojInt64 Int(const MojObject& id, const char* prop) const;
	std::string String(const MojObject& id, const char* prop) const;
	bool Has(const MojObject& id, const char* prop) const;
	MojInt64 LastRev() const { return m_rev; }
	// Highest value of prop among all rows of kind, deleted ones too.
	MojInt64 MaxOf(const char* kind, const char* prop) const;

	// --- the queue of calls not answered yet ---
	size_t Pending() const { return m_queue.size(); }
	// Carry out and answer the oldest call. False when there was none.
	bool Pump();
	// Pump until nothing is queued; returns the number of calls answered.
	int RunUntilIdle();
	// The bus went away: the calls not answered yet never will be.
	void DropPending();

	// --- faults ---
	// The next call of this method is answered with err and changes nothing.
	void FailNext(const std::string& method, MojErr err);
	// The next call of this method returns err and is not queued.
	void RefuseNext(const std::string& method, MojErr err);
	void SetPageLimit(size_t limit) { m_pageLimit = limit; }

	// --- what was called ---
	const std::vector<Call>& Calls() const { return m_calls; }
	size_t CallCount(const std::string& method) const;
	// The n-th (0-based) call of method; fails the test when there is none.
	MojObject CallArgs(const std::string& method, size_t n = 0) const;
	void ClearCalls() { m_calls.clear(); }
	// Slots a caller connected while they were still connected.
	size_t DoubleConnects() const { return m_doubleConnects; }

	// revSet name -> properties, for a kind. Empty for a kind without one.
	static RevSetMap RevSets(const std::string& kind);

	// --- DatabaseInterface ---
	virtual MojErr GetAccount(Signal::SlotRef slot, const MojObject& accountId);
	virtual MojErr SaveAccount(Signal::SlotRef slot, const MojObject& accountObj);
	virtual MojErr DeleteByAccountId(Signal::SlotRef slot, const MojChar* kindId,
									 const MojObject& accountId);
	virtual MojErr DeleteEmailsByFolderIds(Signal::SlotRef slot,
										   const std::vector<MojObject>& folderIds);
	virtual MojErr SaveFolders(Signal::SlotRef slot, const std::vector<MojObject>& folders);
	virtual MojErr GetFolders(Signal::SlotRef slot, const MojObject& accountId);
	virtual MojErr DeleteFolderByServerId(Signal::SlotRef slot, const MojObject& accountId,
										  const std::string& serverId);
	virtual MojErr UpdateFolderSyncKey(Signal::SlotRef slot, const MojObject& folderId,
									   const std::string& syncKey);
	virtual MojErr SavePolicy(Signal::SlotRef slot, const MojObject& policyObj);
	virtual MojErr GetTaskList(Signal::SlotRef slot, const MojObject& accountId);
	virtual MojErr GetCalendar(Signal::SlotRef slot, const MojObject& accountId);
	virtual MojErr PutItems(Signal::SlotRef slot, const std::vector<MojObject>& items);
	virtual MojErr GetById(Signal::SlotRef slot, const MojChar* kindId, const MojObject& id);
	virtual MojErr GetItemsByIds(Signal::SlotRef slot, const MojChar* kindId,
								 const std::vector<MojObject>& ids);
	virtual MojErr DeleteByIds(Signal::SlotRef slot, const MojChar* kindId,
							   const std::vector<MojObject>& ids);
	virtual MojErr DeleteItemsByServerIds(Signal::SlotRef slot, const MojObject& folderId,
										  const std::vector<std::string>& serverIds,
										  const MojChar* kindId);
	virtual MojErr GetItemsByServerIds(Signal::SlotRef slot, const MojChar* scopeProp,
									   const MojObject& scopeValue, const MojChar* kindId,
									   const MojDbQuery::Page& page);
	virtual MojErr MergeItems(Signal::SlotRef slot, const std::vector<MojObject>& items);
	virtual MojErr GetLocalChanges(Signal::SlotRef slot, const MojChar* kindId,
								   const MojChar* scopeProp, const MojObject& scopeValue,
								   const MojChar* revProp,
								   MojInt64 sinceRev, const MojDbQuery::Page& page);
	virtual MojErr GetMaxUpsyncRev(Signal::SlotRef slot, const MojChar* kindId,
								   const MojChar* scopeProp, const MojObject& scopeValue,
								   const MojChar* revProp, bool includeDeleted);
	virtual MojErr GetFolderById(Signal::SlotRef slot, const MojObject& folderId);
	virtual MojErr UpdateFolderUpsyncRev(Signal::SlotRef slot, const MojObject& folderId,
										 MojInt64 upsyncRev, bool supportedSent,
										 const MojObject& pendingIds,
										 const MojObject& pendingDeletes);

private:
	class Reply;
	typedef std::function<MojErr(MojObject&)> Operation;
	typedef std::function<bool(const MojObject&)> Match;

	// Record the call; queue op to run from Pump() and answer slot.
	MojErr Queue(const char* method, const MojObject& args, Signal::SlotRef slot,
				 const Operation& op);

	int Find(const MojObject& id) const;
	MojObject Write(const MojObject& obj, bool merge, bool& foundOut);
	void MarkDeleted(size_t index);
	// Rows a query selects, in order; rows [offset, offset + limit) go into
	// response.results with a "next" page when there are more.
	MojErr FindReply(const std::vector<MojObject>& rows, const MojDbQuery::Page& page,
					 MojObject& response) const;
	std::vector<MojObject> Select(const char* kind, const Match& match, bool includeDeleted) const;
	MojErr DeleteWhere(const char* kind, const Match& match, MojObject& response);
	MojErr WriteReply(const std::vector<MojObject>& items, bool merge, MojObject& response);

	std::vector<MojObject>			m_rows;
	MojInt64						m_rev;
	MojInt64						m_nextId;
	size_t							m_pageLimit;
	std::deque<MojRefCountedPtr<Reply> >	m_queue;
	MojRefCountedPtr<Reply>			m_current;
	std::map<std::string, MojErr>	m_failNext;
	std::map<std::string, MojErr>	m_refuseNext;
	std::vector<Call>				m_calls;
	size_t							m_doubleConnects;
};

#endif /* FAKEEASDATABASE_H_ */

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

// The requests the real DatabaseInterface sends to db8, taken off a
// MojDbServiceClient on a service that records them: kind, where clauses,
// deleted rows, paging and what is written. SyncCommand's tests run against
// FakeEasDatabase, which answers what these queries ask for.

#include <gtest/gtest.h>
#include "data/DatabaseInterface.h"
#include "data/RecordingDbService.h"
#include "db/MojDbServiceClient.h"
#include <string>
#include <vector>

namespace {

class ReplyCounter : public MojSignalHandler
{
public:
	ReplyCounter() : m_replies(0), m_lastErr(MojErrNone), m_slot(this, &ReplyCounter::Response) {}

	MojErr Response(MojObject& response, MojErr err)
	{
		++m_replies;
		m_lastErr = err;
		m_lastResponse = response;
		return MojErrNone;
	}

	int								m_replies;
	MojErr							m_lastErr;
	MojObject						m_lastResponse;
	MojDbClient::Signal::Slot<ReplyCounter>	m_slot;
};

MojObject Str(const char* s)
{
	MojString str;
	(void) str.assign(s);
	return MojObject(str);
}

std::string Json(const MojObject& obj)
{
	MojString json;
	(void) obj.toJson(json);
	return std::string(json.data());
}

struct DatabaseInterfaceTest : public ::testing::Test
{
	DatabaseInterfaceTest() : client(&service), db(client), handler(new ReplyCounter()) {}

	// A slot serves one request at a time.
	MojDbClient::Signal::SlotRef Slot()
	{
		handler->m_slot.cancel();
		return handler->m_slot;
	}

	// The "query" of the last request.
	MojObject Query() const
	{
		MojObject query;
		EXPECT_TRUE(service.Last().payload.get("query", query)) << Json(service.Last().payload);
		return query;
	}

	std::string From() const
	{
		MojString from;
		bool found = false;
		(void) Query().get("from", from, found);
		return found ? std::string(from.data()) : std::string();
	}

	// "<op> <value as JSON>" of the where clause on prop, "" when there is none.
	std::string Where(const char* prop) const
	{
		MojObject where;
		if (!Query().get("where", where)) {
			return std::string();
		}
		for (MojObject::ConstArrayIterator it = where.arrayBegin(); it != where.arrayEnd(); ++it) {
			MojString name, op;
			bool found = false;
			MojObject val;
			if (it->get("prop", name, found) == MojErrNone && found && name == prop) {
				(void) it->get("op", op, found);
				(void) it->get("val", val);
				return std::string(op.data()) + " " + Json(val);
			}
		}
		return std::string();
	}

	size_t WhereCount() const
	{
		MojObject where;
		return Query().get("where", where) ? where.size() : 0;
	}

	// MojDbQuery::includeDeleted() goes out as a clause of its own.
	bool IncludesDeleted() const
	{
		return Where("_del") == "= [false,true]";
	}

	MojInt64 Limit() const
	{
		MojInt64 limit = -1;
		(void) Query().get("limit", limit);
		return limit;
	}

	// "objects" of the last put / merge.
	MojObject Objects() const
	{
		MojObject objects;
		EXPECT_TRUE(service.Last().payload.get("objects", objects)) << Json(service.Last().payload);
		return objects;
	}

	void ExpectSent(const char* method, size_t count)
	{
		ASSERT_EQ(count, service.Requests().size());
		EXPECT_EQ("com.palm.db", service.Last().service);
		EXPECT_EQ(method, service.Last().method);
	}

	RecordingDbService				service;
	MojDbServiceClient				client;
	DatabaseInterface				db;
	MojRefCountedPtr<ReplyCounter>	handler;
};

}  // namespace

TEST_F(DatabaseInterfaceTest, LocalChangesAreReadFromTheWatermarkDeletedRowsIncluded)
{
	MojDbQuery::Page firstPage;
	ASSERT_EQ(MojErrNone, db.GetLocalChanges(Slot(), "com.palm.calendarevent.eas:1", "calendarId",
											 Str("cal-1"), "upsyncRev", 4711, firstPage));
	ExpectSent("find", 1);
	EXPECT_EQ("com.palm.calendarevent.eas:1", From());
	EXPECT_EQ("= \"cal-1\"", Where("calendarId"));
	EXPECT_EQ("> 4711", Where("upsyncRev"));
	EXPECT_TRUE(IncludesDeleted());
	EXPECT_EQ(3u, WhereCount());
	EXPECT_EQ(500, Limit());
	EXPECT_FALSE(Query().contains("page"));
	EXPECT_FALSE(Query().contains("select"));

	// The next page is asked for with the key db8 gave.
	MojDbQuery::Page next;
	ASSERT_EQ(MojErrNone, next.fromObject(Str("AAEC")));
	ASSERT_EQ(MojErrNone, db.GetLocalChanges(Slot(), "com.palm.task.eas:1", "taskListId",
											 Str("list-1"), "syncRev", 0, next));
	ExpectSent("find", 2);
	EXPECT_EQ("com.palm.task.eas:1", From());
	EXPECT_EQ("= \"list-1\"", Where("taskListId"));
	EXPECT_EQ("> 0", Where("syncRev"));
	MojString page;
	bool found = false;
	EXPECT_EQ(MojErrNone, Query().get("page", page, found));
	EXPECT_TRUE(found);
	EXPECT_STREQ("AAEC", page.data());
}

TEST_F(DatabaseInterfaceTest, HighestRevisionIsOneRowReadBackwards)
{
	ASSERT_EQ(MojErrNone, db.GetMaxUpsyncRev(Slot(), "com.palm.contact.eas:1", "accountId",
											 Str("acc-1"), "upsyncRev", false));
	ExpectSent("find", 1);
	EXPECT_EQ("com.palm.contact.eas:1", From());
	EXPECT_EQ("= \"acc-1\"", Where("accountId"));
	// A range on the revSet, not an order: db8 refuses the order here.
	EXPECT_EQ("> 0", Where("upsyncRev"));
	EXPECT_FALSE(Query().contains("orderBy"));
	bool desc = false;
	EXPECT_TRUE(Query().get("desc", desc) && desc);
	EXPECT_EQ(1, Limit());
	EXPECT_FALSE(IncludesDeleted());
	MojObject select;
	ASSERT_TRUE(Query().get("select", select));
	EXPECT_EQ("[\"upsyncRev\"]", Json(select));

	ASSERT_EQ(MojErrNone, db.GetMaxUpsyncRev(Slot(), "com.palm.task.eas:1", "taskListId",
											 Str("list-1"), "syncRev", true));
	ExpectSent("find", 2);
	EXPECT_TRUE(IncludesDeleted());
	EXPECT_EQ("> 0", Where("syncRev"));
	ASSERT_TRUE(Query().get("select", select));
	EXPECT_EQ("[\"syncRev\"]", Json(select));
}

TEST_F(DatabaseInterfaceTest, ExistingItemsAreListedByOneIndexedProperty)
{
	MojDbQuery::Page firstPage;
	ASSERT_EQ(MojErrNone, db.GetItemsByServerIds(Slot(), "folderId", Str("folder-1"),
												 "com.palm.email.eas:1", firstPage));
	ExpectSent("find", 1);
	EXPECT_EQ("com.palm.email.eas:1", From());
	EXPECT_EQ("= \"folder-1\"", Where("folderId"));
	// A serverId clause has no index on these kinds (-3965).
	EXPECT_EQ(1u, WhereCount());
	EXPECT_FALSE(IncludesDeleted());
	EXPECT_EQ(500, Limit());
	MojObject select;
	ASSERT_TRUE(Query().get("select", select));
	EXPECT_EQ(2u, select.size());
	EXPECT_NE(std::string::npos, Json(select).find("\"_id\""));
	EXPECT_NE(std::string::npos, Json(select).find("\"serverId\""));
}

TEST_F(DatabaseInterfaceTest, FolderRecordIsReadAndUpdatedById)
{
	ASSERT_EQ(MojErrNone, db.GetFolderById(Slot(), Str("folder-1")));
	ExpectSent("find", 1);
	EXPECT_EQ("com.palm.folder.eas:1", From());
	EXPECT_EQ("= \"folder-1\"", Where("_id"));

	// Merges, so the folder's other properties stay.
	const MojObject none(MojObject::TypeArray);
	MojObject ids(MojObject::TypeArray);
	(void) ids.push(Str("row-1"));
	MojObject deletes(MojObject::TypeArray);
	(void) deletes.push(Str("srv-2"));
	ASSERT_EQ(MojErrNone, db.UpdateFolderUpsyncRev(Slot(), Str("folder-1"), 4711, false, none, none));
	ExpectSent("merge", 2);
	EXPECT_EQ("[{\"_id\":\"folder-1\",\"lastUpsyncRev\":4711,\"upsyncPendingDeletes\":[],"
			  "\"upsyncPendingIds\":[]}]", Json(Objects()));

	ASSERT_EQ(MojErrNone, db.UpdateFolderUpsyncRev(Slot(), Str("folder-1"), 4712, true, ids, deletes));
	ExpectSent("merge", 3);
	EXPECT_EQ("[{\"_id\":\"folder-1\",\"lastUpsyncRev\":4712,\"supportedSent\":true,"
			  "\"upsyncPendingDeletes\":[\"srv-2\"],\"upsyncPendingIds\":[\"row-1\"]}]", Json(Objects()));

	ASSERT_EQ(MojErrNone, db.UpdateFolderSyncKey(Slot(), Str("folder-1"), "K2"));
	ExpectSent("merge", 4);
	EXPECT_EQ("[{\"_id\":\"folder-1\",\"syncKey\":\"K2\"}]", Json(Objects()));
}

TEST_F(DatabaseInterfaceTest, ItemsArePutMergedAndDeleted)
{
	std::vector<MojObject> items(2);
	ASSERT_EQ(MojErrNone, items[0].fromJson("{\"_id\":\"a\",\"serverId\":\"s-a\"}"));
	ASSERT_EQ(MojErrNone, items[1].fromJson("{\"_id\":\"b\",\"serverId\":\"s-b\"}"));

	ASSERT_EQ(MojErrNone, db.PutItems(Slot(), items));
	ExpectSent("put", 1);
	EXPECT_EQ("[{\"_id\":\"a\",\"serverId\":\"s-a\"},{\"_id\":\"b\",\"serverId\":\"s-b\"}]", Json(Objects()));

	ASSERT_EQ(MojErrNone, db.MergeItems(Slot(), items));
	ExpectSent("merge", 2);
	EXPECT_EQ(2u, Objects().size());

	std::vector<MojObject> ids;
	ids.push_back(Str("a"));
	ids.push_back(Str("b"));
	ASSERT_EQ(MojErrNone, db.DeleteByIds(Slot(), "com.palm.contact.eas:1", ids));
	ExpectSent("del", 3);
	EXPECT_EQ("com.palm.contact.eas:1", From());
	EXPECT_EQ("= [\"a\",\"b\"]", Where("_id"));

	std::vector<std::string> serverIds;
	serverIds.push_back("s-a");
	serverIds.push_back("s-b");
	ASSERT_EQ(MojErrNone, db.DeleteItemsByServerIds(Slot(), Str("folder-1"), serverIds,
													"com.palm.calendarevent.eas:1"));
	ExpectSent("del", 4);
	EXPECT_EQ("com.palm.calendarevent.eas:1", From());
	EXPECT_EQ("= \"folder-1\"", Where("folderId"));
	EXPECT_EQ("= [\"s-a\",\"s-b\"]", Where("serverId"));

	ASSERT_EQ(MojErrNone, db.GetItemsByIds(Slot(), "com.palm.email.eas:1", ids));
	ExpectSent("find", 5);
	EXPECT_EQ("= [\"a\",\"b\"]", Where("_id"));

	ASSERT_EQ(MojErrNone, db.GetById(Slot(), "com.palm.email.eas:1", Str("a")));
	ExpectSent("find", 6);
	EXPECT_EQ("com.palm.email.eas:1", From());
	EXPECT_EQ("= \"a\"", Where("_id"));
}

TEST_F(DatabaseInterfaceTest, NothingToWriteSendsNothing)
{
	// No request means no reply either: a caller must not wait for one.
	const std::vector<MojObject> none;
	EXPECT_EQ(MojErrNone, db.PutItems(Slot(), none));
	EXPECT_EQ(MojErrNone, db.MergeItems(Slot(), none));
	EXPECT_EQ(MojErrNone, db.DeleteByIds(Slot(), "com.palm.contact.eas:1", none));
	EXPECT_EQ(MojErrNone, db.GetItemsByIds(Slot(), "com.palm.contact.eas:1", none));
	EXPECT_EQ(MojErrNone, db.SaveFolders(Slot(), none));
	EXPECT_EQ(MojErrNone, db.DeleteEmailsByFolderIds(Slot(), none));
	EXPECT_EQ(0u, service.Requests().size());
}

TEST_F(DatabaseInterfaceTest, AccountRecordsAreFoundByAccountId)
{
	struct { const char* kind; MojErr (DatabaseInterface::*get)(DatabaseInterface::Signal::SlotRef, const MojObject&); } const cases[] = {
		{ "com.palm.eas.account:1", &DatabaseInterface::GetAccount },
		{ "com.palm.folder.eas:1", &DatabaseInterface::GetFolders },
		{ "com.palm.tasklist.eas:1", &DatabaseInterface::GetTaskList },
		{ "com.palm.calendar.eas:1", &DatabaseInterface::GetCalendar },
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		ASSERT_EQ(MojErrNone, (db.*cases[i].get)(Slot(), Str("acc-1")));
		ExpectSent("find", i + 1);
		EXPECT_EQ(cases[i].kind, From());
		EXPECT_EQ("= \"acc-1\"", Where("accountId"));
		EXPECT_EQ(1u, WhereCount());
	}
}

TEST_F(DatabaseInterfaceTest, AccountTeardownDeletesByAccountAndByFolder)
{
	ASSERT_EQ(MojErrNone, db.DeleteByAccountId(Slot(), "com.palm.folder.eas:1", Str("acc-1")));
	ExpectSent("del", 1);
	EXPECT_EQ("com.palm.folder.eas:1", From());
	EXPECT_EQ("= \"acc-1\"", Where("accountId"));

	std::vector<MojObject> folders;
	folders.push_back(Str("folder-1"));
	folders.push_back(Str("folder-2"));
	ASSERT_EQ(MojErrNone, db.DeleteEmailsByFolderIds(Slot(), folders));
	ExpectSent("del", 2);
	EXPECT_EQ("com.palm.email.eas:1", From());
	EXPECT_EQ("= [\"folder-1\",\"folder-2\"]", Where("folderId"));

	ASSERT_EQ(MojErrNone, db.DeleteFolderByServerId(Slot(), Str("acc-1"), "7"));
	ExpectSent("del", 3);
	EXPECT_EQ("com.palm.folder.eas:1", From());
	EXPECT_EQ("= \"acc-1\"", Where("accountId"));
	EXPECT_EQ("= \"7\"", Where("serverId"));
}

TEST_F(DatabaseInterfaceTest, AccountPolicyAndFoldersArePut)
{
	MojObject record;
	ASSERT_EQ(MojErrNone, record.fromJson("{\"_kind\":\"com.palm.eas.account:1\",\"accountId\":\"acc-1\"}"));

	ASSERT_EQ(MojErrNone, db.SaveAccount(Slot(), record));
	ExpectSent("put", 1);
	EXPECT_EQ(1u, Objects().size());

	ASSERT_EQ(MojErrNone, db.SavePolicy(Slot(), record));
	ExpectSent("put", 2);
	EXPECT_EQ(1u, Objects().size());

	const std::vector<MojObject> folders(3, record);
	ASSERT_EQ(MojErrNone, db.SaveFolders(Slot(), folders));
	ExpectSent("put", 3);
	EXPECT_EQ(3u, Objects().size());
}

// The account record is the email app's too: its Account Settings keep the
// sync frequency, the signature and the notification settings in it. A put
// replaces a record whole, so one that exists is merged into.
TEST_F(DatabaseInterfaceTest, AnAccountThatHasItsRecordIsMergedIntoIt)
{
	MojObject record;
	ASSERT_EQ(MojErrNone, record.fromJson("{\"_kind\":\"com.palm.eas.account:1\",\"_id\":\"rec-1\","
										  "\"accountId\":\"acc-1\"}"));
	ASSERT_EQ(MojErrNone, db.SaveAccount(Slot(), record));
	EXPECT_EQ("merge", service.Last().method);
	EXPECT_EQ(1u, Objects().size());
}

TEST_F(DatabaseInterfaceTest, ReplyReachesTheCallersSlot)
{
	ASSERT_EQ(MojErrNone, db.GetFolderById(handler->m_slot, Str("folder-1")));
	ASSERT_EQ(0, handler->m_replies);

	MojObject reply;
	ASSERT_EQ(MojErrNone, reply.fromJson("{\"returnValue\":true,\"results\":[{\"_id\":\"folder-1\"}]}"));
	EXPECT_EQ(MojErrNone, service.Reply(0, reply));

	EXPECT_EQ(1, handler->m_replies);
	EXPECT_EQ(MojErrNone, handler->m_lastErr);
	EXPECT_TRUE(handler->m_lastResponse.contains("results"));
	handler->m_slot.cancel();
}

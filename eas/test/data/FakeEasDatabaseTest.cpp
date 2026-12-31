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

// FakeEasDatabase is what SyncCommand's tests stand on, so the parts of db8
// it claims to model are pinned here, and its table of revSets is compared
// with the kind files this service installs.

#include <gtest/gtest.h>
#include <gtest/gtest-spi.h>
#include "data/FakeEasDatabase.h"
#include <cstdio>
#include <string>
#include <vector>

namespace {

const char* const kEvent = "com.palm.calendarevent.eas:1";

class Caller : public MojSignalHandler
{
public:
	Caller() : m_replies(0), m_lastErr(MojErrNone), m_db(NULL), m_again(false),
			   m_slot(this, &Caller::Response), m_other(this, &Caller::Response) {}

	MojErr Response(MojObject& response, MojErr err)
	{
		++m_replies;
		m_lastErr = err;
		m_last = response;
		if (m_again) {
			// What a paging caller must not do: use its slot again while the
			// reply on it is being delivered.
			m_again = false;
			(void) m_db->GetCalendar(m_slot, MojObject());
		}
		return MojErrNone;
	}

	MojObject Results() const
	{
		MojObject results;
		(void) m_last.get("results", results);
		return results;
	}

	int				m_replies;
	MojErr			m_lastErr;
	MojObject		m_last;
	FakeEasDatabase*	m_db;
	bool			m_again;
	MojDbClient::Signal::Slot<Caller>	m_slot;
	MojDbClient::Signal::Slot<Caller>	m_other;
};

MojObject Str(const char* s)
{
	MojString str;
	(void) str.assign(s);
	return MojObject(str);
}

// The revSets a kind file declares, as "name: prop prop ...", one a line.
std::string RevSetsInFile(const std::string& path)
{
	FILE* file = fopen(path.c_str(), "r");
	if (!file) {
		return "(cannot read " + path + ")";
	}
	std::string json;
	char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), file)) > 0) {
		json.append(buf, n);
	}
	fclose(file);

	MojObject kind;
	if (kind.fromJson(json.c_str()) != MojErrNone) {
		return "(cannot parse " + path + ")";
	}
	std::string out;
	MojObject revSets;
	(void) kind.get("revSets", revSets);
	for (MojObject::ConstArrayIterator set = revSets.arrayBegin(); set != revSets.arrayEnd(); ++set) {
		MojString name;
		bool found = false;
		(void) set->get("name", name, found);
		out += std::string(name.data()) + ":";
		MojObject props;
		(void) set->get("props", props);
		for (MojObject::ConstArrayIterator prop = props.arrayBegin(); prop != props.arrayEnd(); ++prop) {
			(void) prop->get("name", name, found);
			out += std::string(" ") + name.data();
		}
		out += "\n";
	}
	return out;
}

std::string RevSetsInFake(const char* kind)
{
	std::string out;
	const FakeEasDatabase::RevSetMap sets = FakeEasDatabase::RevSets(kind);
	for (FakeEasDatabase::RevSetMap::const_iterator it = sets.begin(); it != sets.end(); ++it) {
		out += it->first + ":";
		for (size_t i = 0; i < it->second.size(); ++i) {
			out += " " + it->second[i];
		}
		out += "\n";
	}
	return out;
}

}  // namespace

TEST(FakeEasDatabaseTest, RevSetsAreThoseOfTheKindFiles)
{
#ifdef EAS_KINDS_DIR
	const std::string dir(EAS_KINDS_DIR);
	EXPECT_EQ(RevSetsInFile(dir + "/com.palm.calendarevent.eas"), RevSetsInFake(kEvent));
	EXPECT_EQ(RevSetsInFile(dir + "/com.palm.contact.eas"), RevSetsInFake("com.palm.contact.eas:1"));
	EXPECT_EQ(RevSetsInFile(dir + "/com.palm.eas.account"), RevSetsInFake("com.palm.eas.account:1"));
	// No kind of ours without a revSet has gained one.
	EXPECT_EQ("", RevSetsInFile(dir + "/com.palm.email.eas"));
	EXPECT_EQ("", RevSetsInFile(dir + "/com.palm.folder.eas"));
	EXPECT_EQ("", RevSetsInFile(dir + "/com.palm.calendar.eas"));
#endif
	// What marks a row as synced is in none of them: stamping it is no edit.
	const char* const kinds[] = { kEvent, "com.palm.contact.eas:1", "com.palm.task.eas:1" };
	for (size_t i = 0; i < 3; ++i) {
		const std::string sets = RevSetsInFake(kinds[i]) + " ";
		EXPECT_NE(std::string::npos, sets.find(" _del")) << kinds[i];
		EXPECT_EQ(std::string::npos, sets.find(" serverId")) << kinds[i];
		EXPECT_EQ(std::string::npos, sets.find(" folderId")) << kinds[i];
		EXPECT_EQ(std::string::npos, sets.find(" accountId")) << kinds[i];
	}
}

TEST(FakeEasDatabaseTest, RevSetFollowsItsPropertiesOnly)
{
	FakeEasDatabase db;
	const MojObject id = db.Put("{\"_kind\":\"com.palm.calendarevent.eas:1\",\"calendarId\":\"c\",\"subject\":\"a\"}");
	const MojInt64 created = db.Int(id, "_rev");
	EXPECT_EQ(created, db.Int(id, "upsyncRev"));

	db.Merge(id, "{\"serverId\":\"s-1\",\"folderId\":\"f\"}");
	EXPECT_GT(db.Int(id, "_rev"), created);
	EXPECT_EQ(created, db.Int(id, "upsyncRev"));

	db.Merge(id, "{\"subject\":\"a\"}");		// written, not changed
	EXPECT_EQ(created, db.Int(id, "upsyncRev"));

	db.Merge(id, "{\"subject\":\"b\"}");
	EXPECT_EQ(db.Int(id, "_rev"), db.Int(id, "upsyncRev"));
	EXPECT_GT(db.Int(id, "upsyncRev"), created);

	const MojInt64 edited = db.Int(id, "upsyncRev");
	db.Delete(id);
	EXPECT_GT(db.Int(id, "upsyncRev"), edited);
	EXPECT_EQ(0u, db.Rows(kEvent).size());
	EXPECT_EQ(1u, db.Rows(kEvent, true).size());
}

TEST(FakeEasDatabaseTest, CallsAreAnsweredLaterAndInOrder)
{
	FakeEasDatabase db;
	MojRefCountedPtr<Caller> caller(new Caller());
	std::vector<MojObject> items(1);
	ASSERT_EQ(MojErrNone, items[0].fromJson("{\"_kind\":\"com.palm.calendar.eas:1\",\"accountId\":\"acc\"}"));

	ASSERT_EQ(MojErrNone, db.PutItems(caller->m_slot, items));
	ASSERT_EQ(MojErrNone, db.GetCalendar(caller->m_other, Str("acc")));
	// Nothing happened yet: not the write, not a reply.
	EXPECT_EQ(0, caller->m_replies);
	EXPECT_EQ(0u, db.Rows("com.palm.calendar.eas:1").size());
	EXPECT_EQ(2u, db.Pending());

	ASSERT_TRUE(db.Pump());
	EXPECT_EQ(1, caller->m_replies);
	MojObject first;
	ASSERT_TRUE(caller->Results().at(0, first));
	EXPECT_TRUE(first.contains("id"));
	EXPECT_TRUE(first.contains("rev"));

	// The find queued behind the put sees its row.
	ASSERT_TRUE(db.Pump());
	EXPECT_EQ(2, caller->m_replies);
	EXPECT_EQ(1u, caller->Results().size());
	EXPECT_FALSE(db.Pump());
	EXPECT_EQ(2u, db.Calls().size());
	EXPECT_EQ("PutItems", db.Calls()[0].method);
}

TEST(FakeEasDatabaseTest, CancelledCallIsCarriedOutButNotAnswered)
{
	FakeEasDatabase db;
	MojRefCountedPtr<Caller> caller(new Caller());
	std::vector<MojObject> items(1);
	ASSERT_EQ(MojErrNone, items[0].fromJson("{\"_kind\":\"com.palm.calendar.eas:1\",\"accountId\":\"acc\"}"));

	ASSERT_EQ(MojErrNone, db.PutItems(caller->m_slot, items));
	caller->m_slot.cancel();
	EXPECT_EQ(1, db.RunUntilIdle());

	EXPECT_EQ(0, caller->m_replies);
	EXPECT_EQ(1u, db.Rows("com.palm.calendar.eas:1").size());
}

TEST(FakeEasDatabaseTest, FindsPageAndLeaveDeletedRowsOut)
{
	FakeEasDatabase db;
	MojRefCountedPtr<Caller> caller(new Caller());
	std::vector<MojObject> ids;
	for (int i = 0; i < 5; ++i) {
		char json[160];
		snprintf(json, sizeof(json), "{\"_kind\":\"com.palm.calendarevent.eas:1\",\"calendarId\":\"c\","
				 "\"folderId\":\"f\",\"serverId\":\"s-%d\",\"subject\":\"row\"}", i);
		ids.push_back(db.Put(json));
	}
	db.Delete(ids[1]);
	db.SetPageLimit(3);

	// Live rows only, a page at a time.
	MojDbQuery::Page page;
	ASSERT_EQ(MojErrNone, db.GetItemsByServerIds(caller->m_slot, "folderId", Str("f"), kEvent, page));
	db.RunUntilIdle();
	EXPECT_EQ(3u, caller->Results().size());
	MojObject next;
	ASSERT_TRUE(caller->m_last.get("next", next));
	ASSERT_EQ(MojErrNone, page.fromObject(next));
	caller->m_slot.cancel();
	ASSERT_EQ(MojErrNone, db.GetItemsByServerIds(caller->m_slot, "folderId", Str("f"), kEvent, page));
	db.RunUntilIdle();
	EXPECT_EQ(1u, caller->Results().size());
	EXPECT_FALSE(caller->m_last.contains("next"));
	MojObject row;
	ASSERT_TRUE(caller->Results().at(0, row));
	EXPECT_EQ(2u, row.size());		// select: _id and serverId
	caller->m_slot.cancel();

	// The upload index has the deleted row too, behind the live ones.
	db.SetPageLimit(500);
	ASSERT_EQ(MojErrNone, db.GetLocalChanges(caller->m_slot, kEvent, "calendarId", Str("c"),
											 "upsyncRev", 0, MojDbQuery::Page()));
	db.RunUntilIdle();
	ASSERT_EQ(5u, caller->Results().size());
	ASSERT_TRUE(caller->Results().at(4, row));
	bool deleted = false;
	EXPECT_TRUE(row.get("_del", deleted) && deleted);
	caller->m_slot.cancel();

	// Read backwards: the live maximum, or the newest deleted row.
	db.Merge(ids[4], "{\"subject\":\"edited after the delete\"}");
	ASSERT_EQ(MojErrNone, db.GetMaxUpsyncRev(caller->m_slot, kEvent, "calendarId", Str("c"), "upsyncRev", false));
	db.RunUntilIdle();
	ASSERT_TRUE(caller->Results().at(0, row));
	MojInt64 rev = 0;
	EXPECT_TRUE(row.get("upsyncRev", rev));
	EXPECT_EQ(db.Int(ids[4], "upsyncRev"), rev);
	caller->m_slot.cancel();
	ASSERT_EQ(MojErrNone, db.GetMaxUpsyncRev(caller->m_slot, kEvent, "calendarId", Str("c"), "upsyncRev", true));
	db.RunUntilIdle();
	ASSERT_TRUE(caller->Results().at(0, row));
	EXPECT_TRUE(row.get("upsyncRev", rev));
	EXPECT_EQ(db.Int(ids[1], "upsyncRev"), rev);
	EXPECT_LT(rev, db.Int(ids[4], "upsyncRev"));
	caller->m_slot.cancel();
}

TEST(FakeEasDatabaseTest, MergeOntoAMissingRowFailsAsAWhole)
{
	FakeEasDatabase db;
	MojRefCountedPtr<Caller> caller(new Caller());
	const MojObject id = db.Put("{\"_kind\":\"com.palm.calendarevent.eas:1\",\"subject\":\"a\"}");
	std::vector<MojObject> items(2);
	(void) items[0].put("_id", id);
	(void) items[0].putString("subject", "b");
	(void) items[1].putString("_id", "gone");
	(void) items[1].putString("subject", "c");

	ASSERT_EQ(MojErrNone, db.MergeItems(caller->m_slot, items));
	db.RunUntilIdle();

	EXPECT_EQ(MojErrDbObjectNotFound, caller->m_lastErr);
	EXPECT_EQ("a", db.String(id, "subject"));
}

TEST(FakeEasDatabaseTest, FaultsAreInjectedOnce)
{
	FakeEasDatabase db;
	MojRefCountedPtr<Caller> caller(new Caller());

	db.RefuseNext("GetCalendar", MojErrInternal);
	EXPECT_EQ(MojErrInternal, db.GetCalendar(caller->m_slot, Str("acc")));
	EXPECT_EQ(0u, db.Pending());

	db.FailNext("GetCalendar", MojErrInternal);
	EXPECT_EQ(MojErrNone, db.GetCalendar(caller->m_slot, Str("acc")));
	db.RunUntilIdle();
	EXPECT_EQ(1, caller->m_replies);
	EXPECT_EQ(MojErrInternal, caller->m_lastErr);
	caller->m_slot.cancel();

	EXPECT_EQ(MojErrNone, db.GetCalendar(caller->m_slot, Str("acc")));
	db.RunUntilIdle();
	EXPECT_EQ(MojErrNone, caller->m_lastErr);
	EXPECT_EQ(3u, db.CallCount("GetCalendar"));
	caller->m_slot.cancel();
}

namespace {

// Uses its slot again from the handler of the reply on it, without cancel().
void ReuseSlotInItsOwnHandler(FakeEasDatabase& db, const MojRefCountedPtr<Caller>& caller)
{
	caller->m_db = &db;
	caller->m_again = true;
	(void) db.GetCalendar(caller->m_slot, MojObject());
	db.RunUntilIdle();
}

}  // namespace

TEST(FakeEasDatabaseTest, SlotStillConnectedIsRefused)
{
	// Under MojServiceRequest a slot is connected until its handler has
	// returned; connecting it again there corrupts db8's slot lists. The fake
	// has to catch that, or the tests on it cannot.
	FakeEasDatabase db;
	MojRefCountedPtr<Caller> caller(new Caller());

	EXPECT_NONFATAL_FAILURE(ReuseSlotInItsOwnHandler(db, caller), "still connected");
	EXPECT_EQ(1u, db.DoubleConnects());
	EXPECT_EQ(1, caller->m_replies);

	// Two calls on one slot without waiting are the same mistake.
	EXPECT_EQ(MojErrNone, db.GetCalendar(caller->m_slot, MojObject()));
	EXPECT_NONFATAL_FAILURE((void) db.GetCalendar(caller->m_slot, MojObject()), "still connected");
	EXPECT_EQ(2u, db.DoubleConnects());
	db.RunUntilIdle();
	EXPECT_EQ(2, caller->m_replies);

	// After the reply, or after cancel(), the slot is free again.
	EXPECT_EQ(MojErrNone, db.GetCalendar(caller->m_slot, MojObject()));
	caller->m_slot.cancel();
	EXPECT_EQ(MojErrNone, db.GetCalendar(caller->m_slot, MojObject()));
	db.RunUntilIdle();
	EXPECT_EQ(2u, db.DoubleConnects());
	EXPECT_EQ(3, caller->m_replies);
}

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

// The upload half of Sync for the PIM classes: what SyncCommand reads from the
// database, what it puts in its requests, and what it writes back after the
// server's reply. The server's side follows what Exchange Online (EAS 16.1)
// did when the upload was written (see the commit that added it): an Add is
// answered in <Responses> with the new ServerId, a calendar Add also with a
// <Change> for the same item, a request with too many commands with Status 4,
// and an Add whose reply was lost earlier with Status 7 and a new item.

#include <gtest/gtest.h>
#include "commands/SyncTestSupport.h"
#include "client/CommandManager.h"
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {

std::string IdOf(const MojObject& id)
{
	MojString str;
	(void) id.stringValue(str);
	return std::string(str.data());
}

std::string Numbered(const char* prefix, int n)
{
	char buf[48];
	snprintf(buf, sizeof(buf), "%s%03d", prefix, n);
	return buf;
}

// The size of each request a command sent, in order.
std::vector<size_t> Sizes(const TestSyncCommandPtr& command)
{
	std::vector<size_t> sizes;
	for (size_t i = 0; i < command->Requests().size(); ++i) {
		sizes.push_back(command->Request(i).Changes());
	}
	return sizes;
}

std::vector<size_t> SizeList(size_t a, size_t b = 999, size_t c = 999, size_t d = 999, size_t e = 999,
							 size_t f = 999, size_t g = 999, size_t h = 999, size_t i = 999)
{
	const size_t all[] = { a, b, c, d, e, f, g, h, i };
	std::vector<size_t> list;
	for (size_t n = 0; n < sizeof(all) / sizeof(all[0]) && all[n] != 999; ++n) {
		list.push_back(all[n]);
	}
	return list;
}

bool Contains(const std::vector<std::string>& list, const std::string& value)
{
	return std::find(list.begin(), list.end(), value) != list.end();
}

// A folder that uploads, with its container and nothing waiting.
void SetUpUploading(SyncFixture& f)
{
	f.AddFolder(0);
	f.AddContainer();
	f.MarkUploaded();
}

// The command ended, once, and handed its slot back.
void ExpectCompletedOnce(SyncFixture& f, int commands = 1)
{
	EXPECT_EQ(commands, f.client->CompleteCount());
	EXPECT_EQ(0, f.client->GetCommandManager().GetActiveCommandCount());
	EXPECT_EQ(0u, f.db->Pending());
	EXPECT_EQ(0u, f.db->DoubleConnects());
}

class SyncUploadTest : public ::testing::TestWithParam<const char*>
{
};

std::string ClassName(const ::testing::TestParamInfo<const char*>& info)
{
	return info.param;
}

INSTANTIATE_TEST_SUITE_P(Pim, SyncUploadTest,
						 ::testing::Values("Calendar", "Contacts", "Tasks"), ClassName);

}  // namespace

// ---------------------------------------------------------------------------
// The gather
// ---------------------------------------------------------------------------

TEST_P(SyncUploadTest, RowsChangedSinceTheWatermarkAreSent)
{
	SyncFixture f(GetParam());
	f.AddFolder(0);
	f.AddContainer();
	const MojObject untouched = f.AddSynced("untouched", "s-untouched");
	const MojObject edited = f.AddSynced("edited", "s-edited");
	const MojObject removed = f.AddSynced("removed", "s-removed");
	const MojObject elsewhere = f.AddSynced("elsewhere", "s-elsewhere");
	f.db->Merge(elsewhere, "{\"folderId\":\"folder-2\"}");
	f.MarkUploaded();
	const MojInt64 watermark = f.Watermark();

	const MojObject created = f.AddLocal("created");
	f.Retitle(edited, "edited here");
	f.db->Delete(removed);
	f.Retitle(elsewhere, "another folder's row");
	const MojObject shortLived = f.AddLocal("created and deleted");
	f.db->Delete(shortLived);

	TestSyncCommandPtr command = f.NewCommand("K1");
	f.Start(command);

	// Read from the kind's [container, revSet] index, from the watermark on.
	const MojObject query = f.db->CallArgs("GetLocalChanges");
	MojString text;
	bool found = false;
	EXPECT_EQ(MojErrNone, query.get("kind", text, found));
	EXPECT_STREQ(f.Kind(), text.data());
	EXPECT_EQ(MojErrNone, query.get("revProp", text, found));
	EXPECT_STREQ(f.RevProp(), text.data());
	EXPECT_EQ(MojErrNone, query.get("scopeProp", text, found));
	EXPECT_STREQ(f.cls == "Calendar" ? "calendarId" : f.cls == "Tasks" ? "taskListId" : "accountId",
				 text.data());
	MojInt64 since = -1;
	EXPECT_TRUE(query.get("sinceRev", since));
	EXPECT_EQ(watermark, since);

	ASSERT_EQ(1u, command->Requests().size());
	const SyncRequest& request = command->Request(0);
	EXPECT_EQ("K1", request.syncKey);
	EXPECT_EQ("5", request.collectionId);
	// A new row is an Add under its _id, an edited one a Change, a deleted one
	// a Delete; in that order.
	ASSERT_EQ(1u, request.adds.size());
	EXPECT_EQ(IdOf(created), request.adds[0]);
	ASSERT_EQ(1u, request.changes.size());
	EXPECT_EQ("s-edited", request.changes[0]);
	ASSERT_EQ(1u, request.deletes.size());
	EXPECT_EQ("s-removed", request.deletes[0]);
	EXPECT_EQ("ACD", request.order);
	EXPECT_FALSE(Contains(request.changes, "s-untouched"));
	EXPECT_FALSE(Contains(request.changes, "s-elsewhere"));
	EXPECT_FALSE(Contains(request.adds, IdOf(shortLived)));

	const WbxmlNode* data = request.AddData(IdOf(created));
	ASSERT_TRUE(data != NULL);
	EXPECT_EQ("created", data->Text(f.TitleTag()));
	EXPECT_FALSE(data->Has(EasTagCode::AirSync_ServerId));
	data = request.ChangeData("s-edited");
	ASSERT_TRUE(data != NULL);
	EXPECT_EQ("edited here", data->Text(f.TitleTag()));

	f.Drive(command, AcceptAll);
	EXPECT_FALSE(command->Failed());
	ExpectCompletedOnce(f);
	EXPECT_EQ("K2", f.client->GetFolderSyncKeyByServerId("5"));
}

TEST_P(SyncUploadTest, NothingAtOrBelowTheWatermarkIsSent)
{
	SyncFixture f(GetParam());
	f.AddFolder(0);
	f.AddContainer();
	f.AddSynced("one", "s-1");
	const MojObject local = f.AddLocal("made before the watermark");
	f.MarkUploaded();

	TestSyncCommandPtr command = f.Sync("K1");

	ASSERT_EQ(1u, command->Requests().size());
	EXPECT_FALSE(command->Request(0).hasCommands);
	// Once to gather, once at the end to look for changes made meanwhile.
	EXPECT_EQ(2u, f.db->CallCount("GetLocalChanges"));
	EXPECT_FALSE(f.db->Has(local, "serverId"));
	ExpectCompletedOnce(f);
}

TEST_P(SyncUploadTest, FolderWithoutWatermarkUploadsNothingAndGetsOne)
{
	SyncFixture f(GetParam());
	f.AddFolder(-1);
	f.AddContainer();
	const MojObject waiting = f.AddLocal("waiting");
	f.AddSynced("from the server", "s-1");
	ASSERT_FALSE(f.db->Has(f.folderId, "lastUpsyncRev"));

	TestSyncCommandPtr command = f.Sync("K1");

	ASSERT_EQ(1u, command->Requests().size());
	EXPECT_FALSE(command->Request(0).hasCommands);
	EXPECT_TRUE(f.db->Has(f.folderId, "lastUpsyncRev"));
	ExpectCompletedOnce(f);

	// The same for every class: the row made here before the folder had a
	// watermark goes up with the next sync, the one that came from the server
	// does not.
	TestSyncCommandPtr next = f.Sync("K2");
	ASSERT_EQ(1u, next->Request(0).Changes());
	ASSERT_EQ(1u, next->Request(0).adds.size());
	EXPECT_EQ(IdOf(waiting), next->Request(0).adds[0]);
	EXPECT_EQ("srv-" + IdOf(waiting), f.db->String(waiting, "serverId"));

	TestSyncCommandPtr last = f.Sync("K3");
	EXPECT_FALSE(last->Request(0).hasCommands);
}

TEST_P(SyncUploadTest, PrimingRequestCarriesNoChangesTheNextOneDoes)
{
	SyncFixture f(GetParam());
	SetUpUploading(f);
	const MojObject created = f.AddLocal("created");

	TestSyncCommandPtr command = f.NewCommand("0");
	f.Start(command);

	// The server takes no client commands with SyncKey 0.
	ASSERT_EQ(1u, command->Requests().size());
	EXPECT_EQ("0", command->Request(0).syncKey);
	EXPECT_FALSE(command->Request(0).hasCommands);
	EXPECT_FALSE(command->Request(0).root.Has(EasTagCode::AirSync_Options));
	EXPECT_EQ(0u, f.db->CallCount("GetLocalChanges"));

	f.Drive(command, AcceptAll);

	ASSERT_EQ(2u, command->Requests().size());
	EXPECT_EQ("K1", command->Request(1).syncKey);
	ASSERT_EQ(1u, command->Request(1).adds.size());
	EXPECT_EQ(IdOf(created), command->Request(1).adds[0]);
	EXPECT_EQ("srv-" + IdOf(created), f.db->String(created, "serverId"));
	EXPECT_EQ("K2", f.db->String(f.folderId, "syncKey"));
	ExpectCompletedOnce(f);
}

TEST_P(SyncUploadTest, UserCreatedFolderUploadsOnlyItsOwnRows)
{
	SyncFixture f(GetParam());
	const int type = f.cls == "Calendar" ? 13 : f.cls == "Contacts" ? 14 : 15;
	f.AddFolder(0, type);
	f.AddContainer();
	const MojObject mine = f.AddSynced("mine", "s-mine");
	f.MarkUploaded();
	// A row an app just made has no folder: it is the default folder's.
	f.AddLocal("new, no folder yet");
	f.Retitle(mine, "mine, edited");

	TestSyncCommandPtr command = f.Sync("K1");

	ASSERT_EQ(1u, command->Requests().size());
	EXPECT_EQ("C", command->Request(0).order);
	EXPECT_EQ("s-mine", command->Request(0).changes[0]);
	ExpectCompletedOnce(f);
}

TEST_P(SyncUploadTest, UserCreatedFolderDoesNotListAnotherFoldersNewRow)
{
	// A row made while a user-created folder syncs has no folder yet, so it is
	// the default folder's: this one must not keep it as changed meanwhile.
	SyncFixture f(GetParam());
	const int type = f.cls == "Calendar" ? 13 : f.cls == "Contacts" ? 14 : 15;
	f.AddFolder(0, type);
	f.AddContainer();
	f.AddSynced("mine", "s-mine");
	f.MarkUploaded();

	TestSyncCommandPtr first = f.Sync("K1", [&](const SyncRequest& request, size_t n) {
		f.AddLocal("new meanwhile, no folder yet");
		return AcceptAll(request, n);
	});
	EXPECT_FALSE(first->Request(0).hasCommands);

	MojObject pending;
	ASSERT_TRUE(f.db->Row(f.folderId).get("upsyncPendingIds", pending));
	EXPECT_EQ(0u, pending.size());
	EXPECT_EQ(f.db->MaxOf(f.Kind(), f.RevProp()), f.Watermark());

	const size_t readsById = f.db->CallCount("GetItemsByIds");
	TestSyncCommandPtr second = f.Sync("K2");
	EXPECT_FALSE(second->Request(0).hasCommands);
	EXPECT_EQ(readsById, f.db->CallCount("GetItemsByIds"));
}

TEST(SyncUploadGatherTest, RecipientCacheFolderNeverUploads)
{
	SyncFixture f("Contacts");
	f.AddFolder(0, 19);
	f.MarkUploaded();
	const MojInt64 watermark = f.Watermark();
	f.AddLocal("created");

	TestSyncCommandPtr command = f.Sync("K1");

	ASSERT_EQ(1u, command->Requests().size());
	EXPECT_FALSE(command->Request(0).hasCommands);
	EXPECT_FALSE(command->Request(0).hasSupported);
	EXPECT_EQ(0u, f.db->CallCount("GetLocalChanges"));
	EXPECT_EQ(0u, f.db->CallCount("UpdateFolderUpsyncRev"));
	EXPECT_EQ(watermark, f.Watermark());
	ExpectCompletedOnce(f);
}

TEST(SyncUploadGatherTest, EmailFolderIsNotReadForLocalChanges)
{
	SyncFixture f("Email");
	f.AddFolder(0);

	TestSyncCommandPtr command = f.Sync("K1");

	ASSERT_EQ(1u, command->Requests().size());
	EXPECT_FALSE(command->Request(0).hasCommands);
	EXPECT_FALSE(command->Request(0).hasConflict);
	EXPECT_EQ(0u, f.db->CallCount("GetFolderById"));
	EXPECT_EQ(0u, f.db->CallCount("GetLocalChanges"));
	EXPECT_EQ(0u, f.db->CallCount("UpdateFolderUpsyncRev"));
	ExpectCompletedOnce(f);
}

TEST_P(SyncUploadTest, GatherReadsEveryPage)
{
	SyncFixture f(GetParam());
	SetUpUploading(f);
	for (int i = 0; i < 5; ++i) {
		f.AddLocal(Numbered("row", i));
	}
	f.db->SetPageLimit(2);

	TestSyncCommandPtr command = f.Sync("K1");

	// Each page is asked for from the handler of the one before, on one slot;
	// three pages to gather and three to look for changes made meanwhile.
	EXPECT_EQ(6u, f.db->CallCount("GetLocalChanges"));
	EXPECT_EQ(5u, command->Request(0).adds.size());
	EXPECT_EQ(5u, f.LiveRows().size());
	ExpectCompletedOnce(f);
}

TEST(SyncUploadGatherTest, NoContainerYetMeansNothingToUpload)
{
	// No calendar / task list record: no app can have filed a row under one.
	// (Contacts are filed under the account, which always exists.)
	const char* const classes[] = { "Calendar", "Tasks" };
	for (size_t i = 0; i < 2; ++i) {
		SyncFixture f(classes[i]);
		f.AddFolder(0);

		TestSyncCommandPtr command = f.Sync("K1");

		ASSERT_EQ(1u, command->Requests().size());
		EXPECT_FALSE(command->Request(0).hasCommands);
		EXPECT_EQ(0u, f.db->CallCount("GetLocalChanges"));
		EXPECT_EQ(0, f.Watermark());
		ExpectCompletedOnce(f);
	}
}

// ---------------------------------------------------------------------------
// After the reply
// ---------------------------------------------------------------------------

TEST_P(SyncUploadTest, AddReplyStampsServerId)
{
	SyncFixture f(GetParam());
	SetUpUploading(f);
	const MojObject created = f.AddLocal("created");
	const MojInt64 contentRev = f.db->Int(created, f.RevProp());

	TestSyncCommandPtr command = f.Sync("K1");

	EXPECT_EQ("srv-" + IdOf(created), f.db->String(created, "serverId"));
	EXPECT_EQ("folder-1", f.db->String(created, "folderId"));
	EXPECT_EQ("account-1", f.db->String(created, "accountId"));
	EXPECT_EQ("created", f.Title(created));
	EXPECT_EQ(1u, f.LiveRows().size());
	// The stamp is no edit: the row's content revision stays where it was.
	EXPECT_EQ(contentRev, f.db->Int(created, f.RevProp()));
	EXPECT_GT(f.db->Int(created, "_rev"), contentRev);
	ExpectCompletedOnce(f);
}

TEST_P(SyncUploadTest, ChangeForTheNewItemInTheSameReplyMergesIntoItsRow)
{
	// Exchange answers an event Add with a <Change> for that item (it fills in
	// the UID, the organizer and a reminder) next to the <Responses> entry.
	SyncFixture f(GetParam());
	SetUpUploading(f);
	const MojObject created = f.AddLocal("created");
	const SyncReply::Fields fields = Field(f.TitleTag(), "as the server has it");

	TestSyncCommandPtr command = f.Sync("K1", [&](const SyncRequest& request, size_t n) {
		SyncReply reply = AcceptAll(request, n);
		if (!request.adds.empty()) {
			reply.Change("srv-" + request.adds[0], fields);
		}
		return reply;
	});

	const std::vector<MojObject> rows = f.LiveRows();
	ASSERT_EQ(1u, rows.size()) << "the item got a second row";
	EXPECT_EQ(0u, f.db->CallCount("PutItems"));
	EXPECT_EQ("srv-" + IdOf(created), f.db->String(created, "serverId"));
	EXPECT_EQ("as the server has it", f.Title(created));
	ExpectCompletedOnce(f);

	// What the server changed is not sent back to it.
	TestSyncCommandPtr next = f.Sync("K2");
	EXPECT_FALSE(next->Request(0).hasCommands);
}

TEST_P(SyncUploadTest, WatermarkIsTheHighestRevisionDeletedRowsIncluded)
{
	SyncFixture f(GetParam());
	f.AddFolder(0);
	f.AddContainer();
	f.AddSynced("stays", "s-stays");
	const MojObject goes = f.AddSynced("goes", "s-goes");
	f.MarkUploaded();
	f.AddLocal("created");

	// The server deletes an item in the reply that takes our Add.
	TestSyncCommandPtr command = f.Sync("K1", [](const SyncRequest& request, size_t n) {
		return AcceptAll(request, n).Delete("s-goes");
	});

	MojObject row = f.db->Row(goes);
	bool deleted = false;
	ASSERT_TRUE(row.get("_del", deleted) && deleted);
	const MojInt64 deletedRev = f.db->Int(goes, f.RevProp());
	EXPECT_EQ(f.db->MaxOf(f.Kind(), f.RevProp()), deletedRev);
	EXPECT_EQ(deletedRev, f.Watermark());
	// Asked both ways: the live rows, then with the deleted ones.
	ASSERT_EQ(2u, f.db->CallCount("GetMaxUpsyncRev"));
	bool includeDeleted = true;
	EXPECT_TRUE(f.db->CallArgs("GetMaxUpsyncRev", 0).get("includeDeleted", includeDeleted));
	EXPECT_FALSE(includeDeleted);
	EXPECT_TRUE(f.db->CallArgs("GetMaxUpsyncRev", 1).get("includeDeleted", includeDeleted));
	EXPECT_TRUE(includeDeleted);
	ExpectCompletedOnce(f);

	// Or the server's own delete would go back to it as ours.
	TestSyncCommandPtr next = f.Sync("K2");
	ASSERT_EQ(1u, next->Requests().size());
	EXPECT_FALSE(next->Request(0).hasCommands);
	ExpectCompletedOnce(f, 2);
}

TEST_P(SyncUploadTest, NothingIsUploadedTwice)
{
	SyncFixture f(GetParam());
	f.AddFolder(0);
	f.AddContainer();
	const MojObject edited = f.AddSynced("edited", "s-edited");
	const MojObject removed = f.AddSynced("removed", "s-removed");
	f.MarkUploaded();
	f.AddLocal("created");
	f.Retitle(edited, "edited here");
	f.db->Delete(removed);

	TestSyncCommandPtr first = f.Sync("K1");
	EXPECT_EQ("ACD", first->Request(0).order);
	EXPECT_EQ(f.db->MaxOf(f.Kind(), f.RevProp()), f.Watermark());

	// The stamp of the ServerId and the watermark's own write are behind it.
	TestSyncCommandPtr second = f.Sync("K2");
	ASSERT_EQ(1u, second->Requests().size());
	EXPECT_FALSE(second->Request(0).hasCommands);
	EXPECT_FALSE(second->Request(0).hasConflict);
	ExpectCompletedOnce(f, 2);

	// And an edit made after it goes out as a Change of the stamped row.
	f.Retitle(edited, "edited again");
	TestSyncCommandPtr third = f.Sync("K3");
	EXPECT_EQ("C", third->Request(0).order);
	ExpectCompletedOnce(f, 3);
}

TEST_P(SyncUploadTest, ConflictOptionOnlyWithLocalChanges)
{
	SyncFixture f(GetParam());
	SetUpUploading(f);

	TestSyncCommandPtr plain = f.Sync("K1");
	ASSERT_TRUE(plain->Request(0).root.Has(EasTagCode::AirSync_Options));
	EXPECT_FALSE(plain->Request(0).hasConflict);

	f.AddLocal("created");
	TestSyncCommandPtr upload = f.Sync("K2");
	EXPECT_TRUE(upload->Request(0).hasCommands);
	EXPECT_TRUE(upload->Request(0).hasConflict);
	// The client's change wins: <Conflict>0</Conflict>.
	EXPECT_EQ("0", upload->Request(0).root.Text(EasTagCode::AirSync_Conflict));
	// Notes are plain text in the apps, whatever the command's body type.
	EXPECT_EQ("1", upload->Request(0).root.Text(EasTagCode::AirSyncBase_Type));
}

// ---------------------------------------------------------------------------
// Batches
// ---------------------------------------------------------------------------

TEST_P(SyncUploadTest, EditMadeWhileSyncingIsUploadedByTheNextSync)
{
	// The row is edited after it was read for the upload and before the sync
	// has stored its watermark. The server got the first version.
	SyncFixture f(GetParam());
	SetUpUploading(f);
	const MojObject created = f.AddLocal("first version");

	TestSyncCommandPtr first = f.Sync("K1", [&](const SyncRequest& request, size_t n) {
		f.Retitle(created, "edited meanwhile");
		return AcceptAll(request, n);
	});
	ASSERT_EQ(1u, first->Request(0).adds.size());
	const std::string serverId = "srv-" + IdOf(created);
	EXPECT_EQ(serverId, f.db->String(created, "serverId"));
	// The watermark is past the edit all the same; the folder names the row.
	EXPECT_EQ(f.db->MaxOf(f.Kind(), f.RevProp()), f.Watermark());

	TestSyncCommandPtr second = f.Sync("K2");
	ASSERT_EQ("C", second->Request(0).order);
	EXPECT_EQ(serverId, second->Request(0).changes[0]);
	const WbxmlNode* data = second->Request(0).ChangeData(serverId);
	ASSERT_TRUE(data != NULL);
	EXPECT_NE(std::string::npos, data->Text(f.TitleTag()).find("edited meanwhile"));

	TestSyncCommandPtr third = f.Sync("K3");
	EXPECT_FALSE(third->Request(0).hasCommands);
	ExpectCompletedOnce(f, 3);
}

TEST_P(SyncUploadTest, EditOfAnotherRowWhileSyncingIsUploadedByTheNextSync)
{
	// Nothing to upload when the sync starts; a synced row is edited while the
	// server's changes are being stored, which moves the highest revision past it.
	SyncFixture f(GetParam());
	f.AddFolder(0);
	f.AddContainer();
	const MojObject edited = f.AddSynced("as synced", "s-edited");
	f.AddSynced("other", "s-other");
	f.MarkUploaded();
	const SyncReply::Fields fields = Field(f.TitleTag(), "changed on the server");

	TestSyncCommandPtr first = f.Sync("K1", [&](const SyncRequest& request, size_t n) {
		f.Retitle(edited, "edited meanwhile");
		SyncReply reply = AcceptAll(request, n);
		reply.Change("s-other", fields);
		return reply;
	});
	EXPECT_FALSE(first->Request(0).hasCommands);

	TestSyncCommandPtr second = f.Sync("K2");
	ASSERT_FALSE(second->Request(0).changes.empty());
	EXPECT_EQ("s-edited", second->Request(0).changes[0]);
	EXPECT_TRUE(second->Request(0).adds.empty());
	EXPECT_TRUE(second->Request(0).deletes.empty());

	TestSyncCommandPtr third = f.Sync("K3");
	EXPECT_FALSE(third->Request(0).hasCommands);
}

TEST_P(SyncUploadTest, DeleteMadeWhileSyncingIsUploadedByTheNextSync)
{
	SyncFixture f(GetParam());
	f.AddFolder(0);
	f.AddContainer();
	const MojObject removed = f.AddSynced("removed meanwhile", "s-removed");
	f.AddSynced("gone on the server", "s-gone");
	f.MarkUploaded();

	TestSyncCommandPtr first = f.Sync("K1", [&](const SyncRequest& request, size_t n) {
		f.db->Delete(removed);
		SyncReply reply = AcceptAll(request, n);
		reply.Delete("s-gone");
		return reply;
	});
	EXPECT_FALSE(first->Request(0).hasCommands);
	EXPECT_EQ(0u, f.LiveRows().size());

	// Ours goes up; the one the server deleted is not sent back to it.
	TestSyncCommandPtr second = f.Sync("K2");
	ASSERT_EQ("D", second->Request(0).order);
	EXPECT_EQ("s-removed", second->Request(0).deletes[0]);
}

TEST_P(SyncUploadTest, SyncWithoutOtherChangesStoresTheHighestRevision)
{
	// The check for changes made meanwhile must not hold the watermark back
	// for this sync's own writes, or they would go up again every time.
	SyncFixture f(GetParam());
	f.AddFolder(0);
	f.AddContainer();
	f.AddSynced("changed on the server", "s-1");
	f.AddSynced("deleted on the server", "s-2");
	f.MarkUploaded();
	f.AddLocal("created");
	const SyncReply::Fields fields = Field(f.TitleTag(), "new title");

	TestSyncCommandPtr first = f.Sync("K1", [&](const SyncRequest& request, size_t n) {
		SyncReply reply = AcceptAll(request, n);
		reply.Add("s-new", fields).Change("s-1", fields).Delete("s-2");
		return reply;
	});
	EXPECT_EQ(f.db->MaxOf(f.Kind(), f.RevProp()), f.Watermark());

	TestSyncCommandPtr second = f.Sync("K2");
	EXPECT_FALSE(second->Request(0).hasCommands);
}

TEST_P(SyncUploadTest, ChangeInALaterReplyUpdatesTheRowAnEarlierOneCreated)
{
	// More than one request in a command: the server adds an item in its
	// first reply and changes it in the second.
	SyncFixture f(GetParam());
	SetUpUploading(f);
	for (int i = 0; i < 60; ++i) {
		f.AddLocal(Numbered("row", i));
	}
	const SyncReply::Fields added = Field(f.TitleTag(), "as added");
	const SyncReply::Fields changed = Field(f.TitleTag(), "as changed");

	TestSyncCommandPtr command = f.Sync("K1", [&](const SyncRequest& request, size_t n) {
		SyncReply reply = AcceptAll(request, n);
		if (n == 0) {
			reply.Add("s-new", added);
		} else {
			reply.Change("s-new", changed);
		}
		return reply;
	});

	ASSERT_EQ(2u, command->Requests().size());
	const std::vector<MojObject> rows = f.LiveRows();
	EXPECT_EQ(61u, rows.size());
	size_t found = 0;
	for (size_t i = 0; i < rows.size(); ++i) {
		MojObject id;
		ASSERT_TRUE(rows[i].get("_id", id));
		if (f.db->String(id, "serverId") == "s-new") {
			++found;
			EXPECT_NE(std::string::npos, f.Title(id).find("as changed"));
		}
	}
	EXPECT_EQ(1u, found);
	ExpectCompletedOnce(f);
}

TEST_P(SyncUploadTest, RowsChangedWhileSyncingSurviveAFailedSync)
{
	// The sync after the edit cannot read the rows, the one after that can.
	SyncFixture f(GetParam());
	f.AddFolder(0);
	f.AddContainer();
	const MojObject edited = f.AddSynced("as synced", "s-edited");
	const MojObject removed = f.AddSynced("removed meanwhile", "s-removed");
	f.MarkUploaded();
	f.Sync("K1", [&](const SyncRequest& request, size_t n) {
		f.Retitle(edited, "edited meanwhile");
		f.db->Delete(removed);
		return AcceptAll(request, n);
	});

	f.db->FailNext("GetItemsByIds", MojErrInternal);
	TestSyncCommandPtr second = f.Sync("K2");
	EXPECT_FALSE(second->Request(0).hasCommands);

	TestSyncCommandPtr third = f.Sync("K3");
	EXPECT_EQ("CD", third->Request(0).order);

	TestSyncCommandPtr fourth = f.Sync("K4");
	EXPECT_FALSE(fourth->Request(0).hasCommands);
}

TEST_P(SyncUploadTest, TooManyRowsToNameHoldTheWatermarkBack)
{
	// A first sync onto a collection with more local rows than the folder
	// record can list: the watermark stays below them, and they all go up.
	SyncFixture f(GetParam());
	f.AddFolder(-1);
	f.AddContainer();
	for (int i = 0; i < 401; ++i) {
		f.AddLocal(Numbered("row", i));
	}

	TestSyncCommandPtr first = f.Sync("K1");
	EXPECT_FALSE(first->Request(0).hasCommands);
	EXPECT_LT(f.Watermark(), f.db->MaxOf(f.Kind(), f.RevProp()));

	TestSyncCommandPtr second = f.Sync("K2");
	size_t adds = 0;
	for (size_t i = 0; i < second->Requests().size(); ++i) {
		adds += second->Request(i).adds.size();
	}
	EXPECT_EQ(401u, adds);

	TestSyncCommandPtr third = f.Sync("K3");
	EXPECT_FALSE(third->Request(0).hasCommands);
}

TEST_P(SyncUploadTest, WatermarkStaysWhenTheChangedRowsCannotBeReadAgain)
{
	SyncFixture f(GetParam());
	SetUpUploading(f);
	const MojInt64 before = f.Watermark();
	f.AddLocal("created");

	TestSyncCommandPtr command = f.Sync("K1", [&](const SyncRequest& request, size_t n) {
		f.db->FailNext("GetLocalChanges", MojErrInternal);
		return AcceptAll(request, n);
	});

	EXPECT_EQ(before, f.Watermark());
	ExpectCompletedOnce(f);
}

TEST_P(SyncUploadTest, ChangesGoOutFiftyToARequest)
{
	SyncFixture f(GetParam());
	SetUpUploading(f);
	std::vector<MojObject> ids;
	for (int i = 0; i < 120; ++i) {
		ids.push_back(f.AddLocal(Numbered("row", i)));
	}

	TestSyncCommandPtr command = f.Sync("K1");

	ASSERT_EQ(SizeList(50, 50, 20), Sizes(command));
	// Each request with the key of the reply before it.
	EXPECT_EQ("K1", command->Request(0).syncKey);
	EXPECT_EQ("K2", command->Request(1).syncKey);
	EXPECT_EQ("K3", command->Request(2).syncKey);
	EXPECT_EQ("K4", f.db->String(f.folderId, "syncKey"));
	// All of them, in the order they were made.
	std::vector<std::string> sent;
	for (size_t i = 0; i < command->Requests().size(); ++i) {
		const std::vector<std::string>& adds = command->Request(i).adds;
		sent.insert(sent.end(), adds.begin(), adds.end());
		EXPECT_TRUE(command->Request(i).hasConflict);
	}
	ASSERT_EQ(ids.size(), sent.size());
	for (size_t i = 0; i < ids.size(); ++i) {
		EXPECT_EQ(IdOf(ids[i]), sent[i]);
		EXPECT_EQ("srv-" + IdOf(ids[i]), f.db->String(ids[i], "serverId"));
	}
	// One command, one watermark at the end.
	EXPECT_EQ(1u, f.db->CallCount("UpdateFolderUpsyncRev"));
	EXPECT_EQ(f.db->MaxOf(f.Kind(), f.RevProp()), f.Watermark());
	EXPECT_EQ(120u, f.LiveRows().size());
	ExpectCompletedOnce(f);
}

TEST_P(SyncUploadTest, BatchesAreFilledAddsThenChangesThenDeletes)
{
	SyncFixture f(GetParam());
	f.AddFolder(0);
	f.AddContainer();
	std::vector<MojObject> edited, removed;
	for (int i = 0; i < 30; ++i) {
		edited.push_back(f.AddSynced(Numbered("edit", i), Numbered("s-edit", i)));
		removed.push_back(f.AddSynced(Numbered("del", i), Numbered("s-del", i)));
	}
	f.MarkUploaded();
	for (int i = 0; i < 30; ++i) {
		f.db->Delete(removed[static_cast<size_t>(i)]);
		f.Retitle(edited[static_cast<size_t>(i)], Numbered("edited", i));
		f.AddLocal(Numbered("new", i));
	}

	TestSyncCommandPtr command = f.Sync("K1");

	ASSERT_EQ(SizeList(50, 40), Sizes(command));
	EXPECT_EQ(std::string(30, 'A') + std::string(20, 'C'), command->Request(0).order);
	EXPECT_EQ(std::string(10, 'C') + std::string(30, 'D'), command->Request(1).order);
	EXPECT_EQ("s-edit000", command->Request(0).changes[0]);
	EXPECT_EQ("s-edit020", command->Request(1).changes[0]);
	EXPECT_EQ("s-del029", command->Request(1).deletes[29]);
	EXPECT_EQ(60u, f.LiveRows().size());
	ExpectCompletedOnce(f);

	TestSyncCommandPtr next = f.Sync("K3");
	EXPECT_FALSE(next->Request(0).hasCommands);
}

TEST_P(SyncUploadTest, ServerAnswersBeforeTheDatabaseDoes)
{
	// Every reply from the server is delivered while the writes of the one
	// before are still queued: nothing may be connected twice or be lost.
	SyncFixture f(GetParam());
	SetUpUploading(f);
	std::vector<MojObject> ids;
	for (int i = 0; i < 120; ++i) {
		ids.push_back(f.AddLocal(Numbered("row", i)));
	}

	TestSyncCommandPtr command = f.Sync("K1", [&](const SyncRequest& request, size_t n) {
		SyncReply reply = AcceptAll(request, n);
		// As Exchange does for events; here for every class.
		for (size_t i = 0; i < request.adds.size(); ++i) {
			reply.Change("srv-" + request.adds[i], Field(f.TitleTag(), "from the server"));
		}
		return reply;
	}, true);

	EXPECT_EQ(SizeList(50, 50, 20), Sizes(command));
	EXPECT_EQ(120u, f.LiveRows().size());
	for (size_t i = 0; i < ids.size(); ++i) {
		EXPECT_EQ("srv-" + IdOf(ids[i]), f.db->String(ids[i], "serverId"));
		EXPECT_EQ("from the server", f.Title(ids[i]));
	}
	EXPECT_EQ(f.db->MaxOf(f.Kind(), f.RevProp()), f.Watermark());
	ExpectCompletedOnce(f);

	TestSyncCommandPtr next = f.Sync("K4", AcceptAll, true);
	EXPECT_FALSE(next->Request(0).hasCommands);
	ExpectCompletedOnce(f, 2);
}

// ---------------------------------------------------------------------------
// Refusals
// ---------------------------------------------------------------------------

namespace {

// Refuses, as a whole, every request that carries the Add of one row.
struct PoisonedServer
{
	PoisonedServer(const std::string& clientId, int status, bool beforeCollection)
	: m_clientId(clientId), m_status(status), m_beforeCollection(beforeCollection) {}

	SyncReply operator()(const SyncRequest& request, size_t n) const
	{
		if (Contains(request.adds, m_clientId)) {
			return m_beforeCollection ? SyncReply().Refuse(m_status) : SyncReply().Status(m_status);
		}
		return AcceptAll(request, n);
	}

	std::string	m_clientId;
	int			m_status;
	bool		m_beforeCollection;
};

void RefusedBatchIsHalved(const char* cls, int status, bool beforeCollection)
{
	SyncFixture f(cls);
	SetUpUploading(f);
	std::vector<MojObject> ids;
	for (int i = 0; i < 8; ++i) {
		ids.push_back(f.AddLocal(Numbered("row", i)));
	}
	const MojObject refused = ids[5];

	TestSyncCommandPtr command = f.Sync("K1", PoisonedServer(IdOf(refused), status, beforeCollection));

	// 8 refused -> 4 accepted -> the other 4 refused -> 2 refused -> 1
	// accepted -> back up to 2, refused -> the bad one alone, refused and
	// left out -> the last two, one at a time and then two at a time again.
	EXPECT_EQ(SizeList(8, 4, 4, 2, 1, 2, 1, 1, 1), Sizes(command));
	for (size_t i = 0; i < ids.size(); ++i) {
		if (i == 5) {
			EXPECT_FALSE(f.db->Has(ids[i], "serverId"));
		} else {
			EXPECT_EQ("srv-" + IdOf(ids[i]), f.db->String(ids[i], "serverId")) << i;
		}
	}
	EXPECT_FALSE(command->Failed());
	ExpectCompletedOnce(f);

	// The watermark passes the refused row, so the folder keeps syncing.
	EXPECT_GE(f.Watermark(), f.db->Int(refused, f.RevProp()));
	TestSyncCommandPtr next = f.Sync("K9");
	EXPECT_FALSE(next->Request(0).hasCommands);
}

}  // namespace

TEST_P(SyncUploadTest, RefusedRequestIsSentAgainInHalves)
{
	RefusedBatchIsHalved(GetParam(), 4, true);
}

TEST_P(SyncUploadTest, RefusedCollectionIsSentAgainInHalves)
{
	RefusedBatchIsHalved(GetParam(), 6, false);
}

TEST_P(SyncUploadTest, BatchGrowsBackAfterARefusal)
{
	// Too many at once is all the server objects to here.
	SyncFixture f(GetParam());
	SetUpUploading(f);
	for (int i = 0; i < 60; ++i) {
		f.AddLocal(Numbered("row", i));
	}

	TestSyncCommandPtr command = f.Sync("K1", [](const SyncRequest& request, size_t n) {
		return request.Changes() > 20 ? SyncReply().Refuse(4) : AcceptAll(request, n);
	});

	// 50 refused, 25 refused, 12 accepted, 24 refused, 12 accepted twice (the
	// batch is back at 24 but 12 are left each time it matters), ...
	const std::vector<size_t> sizes = Sizes(command);
	ASSERT_GE(sizes.size(), 5u);
	EXPECT_EQ(50u, sizes[0]);
	EXPECT_EQ(25u, sizes[1]);
	EXPECT_EQ(12u, sizes[2]);
	EXPECT_EQ(24u, sizes[3]);
	EXPECT_EQ(12u, sizes[4]);
	size_t accepted = 0;
	for (size_t i = 0; i < sizes.size(); ++i) {
		accepted += sizes[i] <= 20 ? sizes[i] : 0;
	}
	EXPECT_EQ(60u, accepted);
	const std::vector<MojObject> rows = f.LiveRows();
	ASSERT_EQ(60u, rows.size());
	for (size_t i = 0; i < rows.size(); ++i) {
		EXPECT_TRUE(rows[i].contains("serverId")) << i;
	}
	ExpectCompletedOnce(f);
}

TEST_P(SyncUploadTest, ChangeRefusedOnItsOwnIsLeftOut)
{
	SyncFixture f(GetParam());
	SetUpUploading(f);
	const MojObject refused = f.AddLocal("the server will not have this");

	TestSyncCommandPtr command = f.Sync("K1", PoisonedServer(IdOf(refused), 6, false));

	// Without it there is nothing left: a plain request ends the sync.
	EXPECT_EQ(SizeList(1, 0), Sizes(command));
	EXPECT_FALSE(command->Request(1).hasConflict);
	EXPECT_FALSE(f.db->Has(refused, "serverId"));
	EXPECT_GE(f.Watermark(), f.db->Int(refused, f.RevProp()));
	EXPECT_FALSE(command->Failed());
	ExpectCompletedOnce(f);
}

TEST_P(SyncUploadTest, EditRefusedOnItsOwnIsLeftOut)
{
	SyncFixture f(GetParam());
	f.AddFolder(0);
	f.AddContainer();
	const MojObject bad = f.AddSynced("bad", "s-bad");
	const MojObject good = f.AddSynced("good", "s-good");
	f.MarkUploaded();
	f.Retitle(bad, "the server will not have this");
	f.Retitle(good, "fine");

	TestSyncCommandPtr command = f.Sync("K1", [](const SyncRequest& request, size_t n) {
		return Contains(request.changes, "s-bad") ? SyncReply().Status(6) : AcceptAll(request, n);
	});

	// Both refused, the bad one alone refused and left out, the good one sent.
	EXPECT_EQ(SizeList(2, 1, 1), Sizes(command));
	EXPECT_EQ("s-bad", command->Request(1).changes[0]);
	EXPECT_EQ("s-good", command->Request(2).changes[0]);
	EXPECT_FALSE(command->Failed());
	ExpectCompletedOnce(f);
	EXPECT_EQ(f.db->MaxOf(f.Kind(), f.RevProp()), f.Watermark());
}

TEST_P(SyncUploadTest, RefusalOfARequestWithoutChangesFails)
{
	SyncFixture f(GetParam());
	SetUpUploading(f);
	const MojInt64 watermark = f.Watermark();

	TestSyncCommandPtr command = f.Sync("K1", [](const SyncRequest&, size_t) {
		return SyncReply().Refuse(4);
	});

	EXPECT_EQ(1u, command->Requests().size());
	EXPECT_EQ(1, command->Failures());
	EXPECT_EQ("Sync protocol error", command->FailureText());
	EXPECT_EQ(watermark, f.Watermark());
	ExpectCompletedOnce(f);
}

TEST_P(SyncUploadTest, AddTheServerAlreadyHasIsReplacedByItsCopy)
{
	// The reply to an earlier Add was lost. Sent again, the server answers
	// Status 7 without a ServerId and sends the item down as a new one.
	SyncFixture f(GetParam());
	SetUpUploading(f);
	const MojObject created = f.AddLocal("created");
	const SyncReply::Fields fields = Field(f.TitleTag(), "created");

	TestSyncCommandPtr command = f.Sync("K1", [&](const SyncRequest& request, size_t) {
		SyncReply reply;
		reply.Key("K2");
		if (!request.adds.empty()) {
			reply.AddResponse(request.adds[0], "", 7).Add("s-kept", fields);
		}
		return reply;
	});

	const std::vector<MojObject> rows = f.LiveRows();
	ASSERT_EQ(1u, rows.size());
	MojObject keptId;
	ASSERT_TRUE(rows[0].get("_id", keptId));
	EXPECT_NE(IdOf(created), IdOf(keptId));
	EXPECT_EQ("s-kept", f.db->String(keptId, "serverId"));
	EXPECT_EQ("created", f.Title(keptId));
	bool deleted = false;
	EXPECT_TRUE(f.db->Row(created).get("_del", deleted) && deleted);
	EXPECT_FALSE(command->Failed());
	ExpectCompletedOnce(f);

	// The removed row had no ServerId: it is not a delete to upload.
	TestSyncCommandPtr next = f.Sync("K2");
	EXPECT_FALSE(next->Request(0).hasCommands);
}

TEST_P(SyncUploadTest, ItemRefusedInResponsesIsNotStamped)
{
	SyncFixture f(GetParam());
	SetUpUploading(f);
	const MojObject good = f.AddLocal("good");
	const MojObject bad = f.AddLocal("bad");

	TestSyncCommandPtr command = f.Sync("K1", [&](const SyncRequest& request, size_t) {
		SyncReply reply;
		reply.Key("K2");
		if (!request.adds.empty()) {
			reply.AddResponse(IdOf(good), "s-good").AddResponse(IdOf(bad), "", 6);
		}
		return reply;
	});

	EXPECT_EQ("s-good", f.db->String(good, "serverId"));
	EXPECT_FALSE(f.db->Has(bad, "serverId"));
	EXPECT_EQ(2u, f.LiveRows().size());
	ExpectCompletedOnce(f);
}

TEST_P(SyncUploadTest, VerdictsOnChangesAndDeletesWriteNothing)
{
	// <Responses> entries for a Change or a Delete (the server sends them
	// for the ones it refused), and one for a ClientId that is not ours.
	SyncFixture f(GetParam());
	f.AddFolder(0);
	f.AddContainer();
	const MojObject edited = f.AddSynced("edited", "s-edited");
	const MojObject removed = f.AddSynced("removed", "s-removed");
	f.MarkUploaded();
	f.Retitle(edited, "edited here");
	f.db->Delete(removed);

	TestSyncCommandPtr command = f.Sync("K1", [](const SyncRequest& request, size_t) {
		SyncReply reply;
		reply.Key("K2");
		if (request.hasCommands) {
			reply.ChangeResponse("s-edited", 8).DeleteResponse("s-removed", 8)
				 .AddResponse("not-a-row-of-ours", "s-stray");
		}
		return reply;
	});

	EXPECT_EQ("CD", command->Request(0).order);
	EXPECT_EQ(0u, f.db->CallCount("MergeItems"));
	EXPECT_EQ(0u, f.db->CallCount("PutItems"));
	EXPECT_EQ(0u, f.db->CallCount("DeleteByIds"));
	EXPECT_EQ("s-edited", f.db->String(edited, "serverId"));
	EXPECT_EQ(1u, f.LiveRows().size());
	EXPECT_FALSE(command->Failed());
	ExpectCompletedOnce(f);
}

// ---------------------------------------------------------------------------
// Failures
// ---------------------------------------------------------------------------

namespace {

enum Mishap { HttpError, TransportError, BrokenBody, EmptyBody };

void NothingIsMarkedUploaded(const char* cls, Mishap mishap)
{
	SyncFixture f(cls);
	f.AddFolder(0);
	f.AddContainer();
	const MojObject edited = f.AddSynced("edited", "s-edited");
	f.MarkUploaded();
	const MojInt64 watermark = f.Watermark();
	const MojObject created = f.AddLocal("created");
	f.Retitle(edited, "edited here");

	TestSyncCommandPtr command = f.NewCommand("K1");
	f.Start(command);
	ASSERT_EQ("AC", command->Request(0).order);
	f.db->ClearCalls();

	switch (mishap) {
		case HttpError:
			command->ReplyHttp(500);
			break;
		case TransportError:
			command->ReplyTransportError();
			break;
		case BrokenBody: {
			// A WBXML header that announces a string table running past the end.
			const unsigned char junk[] = { 0x03, 0x01, 0x6A, 0x7F, 0x45 };
			command->ReplyBody(200, std::vector<unsigned char>(junk, junk + sizeof(junk)));
			break;
		}
		case EmptyBody:
			// No verdict on what was sent.
			command->ReplyBody(200, std::vector<unsigned char>());
			break;
	}
	f.db->RunUntilIdle();

	EXPECT_FALSE(command->Waiting());
	EXPECT_EQ(1u, command->Requests().size());
	if (mishap == EmptyBody) {
		EXPECT_FALSE(command->Failed());
	} else {
		EXPECT_EQ(1, command->Failures());
		EXPECT_EQ(mishap == TransportError ? MailError::CONNECTION_FAILED : MailError::INTERNAL_ERROR,
				  command->FailureCode());
		EXPECT_EQ(0u, f.db->Calls().size()) << "a failed sync wrote to the database";
	}
	EXPECT_FALSE(f.db->Has(created, "serverId"));
	EXPECT_EQ(0u, f.db->CallCount("MergeItems"));
	EXPECT_EQ(0u, f.db->CallCount("UpdateFolderUpsyncRev"));
	EXPECT_EQ(watermark, f.Watermark());
	ExpectCompletedOnce(f);

	// The same changes go out on the next sync.
	TestSyncCommandPtr next = f.Sync("K1");
	EXPECT_EQ("AC", next->Request(0).order);
	EXPECT_EQ(IdOf(created), next->Request(0).adds[0]);
	EXPECT_EQ("srv-" + IdOf(created), f.db->String(created, "serverId"));
	ExpectCompletedOnce(f, 2);
}

}  // namespace

TEST_P(SyncUploadTest, HttpErrorMarksNothingUploaded)
{
	NothingIsMarkedUploaded(GetParam(), HttpError);
}

TEST_P(SyncUploadTest, TransportFailureMarksNothingUploaded)
{
	NothingIsMarkedUploaded(GetParam(), TransportError);
}

TEST_P(SyncUploadTest, UnreadableReplyMarksNothingUploaded)
{
	NothingIsMarkedUploaded(GetParam(), BrokenBody);
}

TEST_P(SyncUploadTest, EmptyReplyToChangesMarksNothingUploaded)
{
	NothingIsMarkedUploaded(GetParam(), EmptyBody);
}

TEST_P(SyncUploadTest, InvalidSyncKeyIsForgottenAndTheCommandFails)
{
	SyncFixture f(GetParam());
	SetUpUploading(f);
	const MojInt64 watermark = f.Watermark();
	const MojObject created = f.AddLocal("created");

	TestSyncCommandPtr command = f.Sync("K1", [](const SyncRequest&, size_t) {
		return SyncReply().Status(3);
	});

	// "0" on the folder record and in the client: the next sync primes again.
	EXPECT_EQ("0", f.db->String(f.folderId, "syncKey"));
	EXPECT_EQ("0", f.client->GetFolderSyncKeyByServerId("5"));
	EXPECT_EQ(1u, command->Requests().size());
	EXPECT_EQ(1, command->Failures());
	EXPECT_EQ("Invalid sync key", command->FailureText());
	EXPECT_FALSE(f.db->Has(created, "serverId"));
	EXPECT_EQ(watermark, f.Watermark());
	ExpectCompletedOnce(f);
}

TEST_P(SyncUploadTest, InvalidSyncKeyFailsOnceWhenTheResetCannotBeStored)
{
	{
		SyncFixture f(GetParam());
		SetUpUploading(f);
		f.db->FailNext("UpdateFolderSyncKey", MojErrInternal);
		TestSyncCommandPtr command = f.Sync("K1", [](const SyncRequest&, size_t) {
			return SyncReply().Status(3);
		});
		EXPECT_EQ(1, command->Failures());
		EXPECT_EQ("K1", f.db->String(f.folderId, "syncKey"));
		ExpectCompletedOnce(f);
	}
	{
		SyncFixture f(GetParam());
		SetUpUploading(f);
		f.db->RefuseNext("UpdateFolderSyncKey", MojErrInternal);
		TestSyncCommandPtr command = f.Sync("K1", [](const SyncRequest&, size_t) {
			return SyncReply().Status(3);
		});
		EXPECT_EQ(1, command->Failures());
		ExpectCompletedOnce(f);
	}
}

TEST_P(SyncUploadTest, ServerErrorFailsAndMarksNothingUploaded)
{
	SyncFixture f(GetParam());
	SetUpUploading(f);
	const MojInt64 watermark = f.Watermark();
	const MojObject created = f.AddLocal("created");

	TestSyncCommandPtr command = f.Sync("K1", [](const SyncRequest&, size_t) {
		return SyncReply().Status(5);
	});

	EXPECT_EQ(1, command->Failures());
	EXPECT_EQ("Server error", command->FailureText());
	EXPECT_FALSE(f.db->Has(created, "serverId"));
	EXPECT_EQ(watermark, f.Watermark());
	ExpectCompletedOnce(f);
}

namespace {

enum GatherFault {
	GatherReplyFails, GatherRefused, SecondPageReplyFails, SecondPageRefused,
	ContainerReplyFails, ContainerRefused
};

// The local changes cannot be read. The sync goes on without them, and must
// leave them to be read: the watermark stays where it is.
void FailedGatherLeavesTheChanges(const char* cls, GatherFault fault)
{
	SyncFixture f(cls);
	SetUpUploading(f);
	const MojInt64 watermark = f.Watermark();
	std::vector<MojObject> ids;
	for (int i = 0; i < 3; ++i) {
		ids.push_back(f.AddLocal(Numbered("row", i)));
	}
	f.db->SetPageLimit(2);
	const char* const lookup = f.cls == "Calendar" ? "GetCalendar"
							 : f.cls == "Tasks" ? "GetTaskList" : NULL;
	if (!lookup && (fault == ContainerReplyFails || fault == ContainerRefused)) {
		return;		// contacts are filed under the account: nothing to look up
	}

	TestSyncCommandPtr command = f.NewCommand("K1");
	switch (fault) {
		case GatherReplyFails:		f.db->FailNext("GetLocalChanges", MojErrInternal); break;
		case GatherRefused:			f.db->RefuseNext("GetLocalChanges", MojErrInternal); break;
		case ContainerReplyFails:	f.db->FailNext(lookup, MojErrInternal); break;
		case ContainerRefused:		f.db->RefuseNext(lookup, MojErrInternal); break;
		default:					break;
	}
	f.client->GetCommandManager().RunCommand(CommandManager::CommandPtr(command.get()));
	if (fault == SecondPageRefused) {
		// The first page is asked for; the second will be from its handler.
		while (f.db->CallCount("GetLocalChanges") < 1 && f.db->Pump()) {
		}
		f.db->RefuseNext("GetLocalChanges", MojErrInternal);
	} else if (fault == SecondPageReplyFails) {
		while (f.db->CallCount("GetLocalChanges") < 2 && f.db->Pump()) {
		}
		f.db->FailNext("GetLocalChanges", MojErrInternal);
	}

	// The server has something for us in the same sync.
	const SyncReply::Fields fields = Field(f.TitleTag(), "from the server");
	f.Drive(command, [&](const SyncRequest& request, size_t n) {
		return AcceptAll(request, n).Add("s-down", fields);
	});

	ASSERT_EQ(1u, command->Requests().size());
	// Nothing, rather than the half that was read.
	EXPECT_FALSE(command->Request(0).hasCommands);
	EXPECT_FALSE(command->Failed());
	ExpectCompletedOnce(f);
	EXPECT_EQ(4u, f.LiveRows().size());
	EXPECT_EQ(watermark, f.Watermark());
	EXPECT_EQ(0u, f.db->CallCount("UpdateFolderUpsyncRev"));

	// The next sync uploads them. (It also sends back the item this one
	// downloaded, as a Change: the price of a watermark that did not move.)
	f.db->SetPageLimit(500);
	TestSyncCommandPtr next = f.Sync("K2");
	ASSERT_EQ(1u, next->Requests().size());
	ASSERT_EQ(3u, next->Request(0).adds.size());
	for (size_t i = 0; i < ids.size(); ++i) {
		EXPECT_EQ(IdOf(ids[i]), next->Request(0).adds[i]);
		EXPECT_EQ("srv-" + IdOf(ids[i]), f.db->String(ids[i], "serverId"));
	}
	ASSERT_EQ(1u, next->Request(0).changes.size());
	EXPECT_EQ("s-down", next->Request(0).changes[0]);
	EXPECT_EQ(f.db->MaxOf(f.Kind(), f.RevProp()), f.Watermark());
	ExpectCompletedOnce(f, 2);
}

}  // namespace

TEST_P(SyncUploadTest, FailedGatherLeavesTheChangesForTheNextSync)
{
	FailedGatherLeavesTheChanges(GetParam(), GatherReplyFails);
	FailedGatherLeavesTheChanges(GetParam(), GatherRefused);
}

TEST_P(SyncUploadTest, GatherFailingHalfWayUploadsNothing)
{
	FailedGatherLeavesTheChanges(GetParam(), SecondPageReplyFails);
	FailedGatherLeavesTheChanges(GetParam(), SecondPageRefused);
}

TEST_P(SyncUploadTest, FailedContainerLookupLeavesTheChangesForTheNextSync)
{
	FailedGatherLeavesTheChanges(GetParam(), ContainerReplyFails);
	FailedGatherLeavesTheChanges(GetParam(), ContainerRefused);
}

TEST_P(SyncUploadTest, UnreadableFolderRecordSyncsWithoutUpload)
{
	{
		SyncFixture f(GetParam());
		SetUpUploading(f);
		f.AddLocal("created");
		f.db->FailNext("GetFolderById", MojErrInternal);
		TestSyncCommandPtr command = f.Sync("K1");
		ASSERT_EQ(1u, command->Requests().size());
		EXPECT_FALSE(command->Request(0).hasCommands);
		EXPECT_EQ(0u, f.db->CallCount("UpdateFolderUpsyncRev"));
		ExpectCompletedOnce(f);
	}
	{
		SyncFixture f(GetParam());
		SetUpUploading(f);
		f.AddLocal("created");
		f.db->RefuseNext("GetFolderById", MojErrInternal);
		TestSyncCommandPtr command = f.Sync("K1");
		ASSERT_EQ(1u, command->Requests().size());
		EXPECT_FALSE(command->Request(0).hasCommands);
		ExpectCompletedOnce(f);
	}
}

TEST_P(SyncUploadTest, WatermarkStaysWhenTheHighestRevisionCannotBeRead)
{
	for (int which = 0; which < 2; ++which) {
		SyncFixture f(GetParam());
		SetUpUploading(f);
		const MojInt64 watermark = f.Watermark();
		const MojObject created = f.AddLocal("created");

		TestSyncCommandPtr command = f.NewCommand("K1");
		f.Start(command);
		// The first read (live rows) or the second (deleted rows) fails.
		if (which == 0) {
			f.db->FailNext("GetMaxUpsyncRev", MojErrInternal);
			f.Drive(command, AcceptAll);
		} else {
			command->Reply(AcceptAll(command->Request(0), 0));
			while (f.db->CallCount("GetMaxUpsyncRev") < 2 && f.db->Pump()) {
			}
			f.db->FailNext("GetMaxUpsyncRev", MojErrInternal);
			f.db->RunUntilIdle();
		}

		EXPECT_EQ("srv-" + IdOf(created), f.db->String(created, "serverId"));
		EXPECT_EQ(watermark, f.Watermark()) << which;
		EXPECT_FALSE(command->Failed());
		ExpectCompletedOnce(f);
	}
}

TEST_P(SyncUploadTest, CommandCompletesOnceWhateverWriteFails)
{
	const char* const methods[] = {
		"PutItems", "MergeItems", "DeleteItemsByServerIds", "DeleteByIds", "UpdateFolderSyncKey",
		"GetItemsByServerIds", "GetMaxUpsyncRev", "UpdateFolderUpsyncRev"
	};
	for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); ++i) {
		for (int refuse = 0; refuse < 2; ++refuse) {
			SyncFixture f(GetParam());
			f.AddFolder(0);
			f.AddContainer();
			f.AddSynced("known", "s-known");
			f.AddSynced("goes", "s-goes");
			f.MarkUploaded();
			const MojObject created = f.AddLocal("created");
			const MojObject resent = f.AddLocal("sent before, reply lost");
			const SyncReply::Fields fields = Field(f.TitleTag(), "from the server");

			TestSyncCommandPtr command = f.NewCommand("K1");
			f.Start(command);
			ASSERT_EQ("AA", command->Request(0).order);
			if (refuse) {
				f.db->RefuseNext(methods[i], MojErrInternal);
			} else {
				f.db->FailNext(methods[i], MojErrInternal);
			}
			// A reply that makes the command use every kind of write.
			command->Reply(SyncReply().Key("K2")
				.AddResponse(IdOf(created), "s-created").AddResponse(IdOf(resent), "", 7)
				.Add("s-new", fields).Change("s-known", fields).Delete("s-goes"));
			f.db->RunUntilIdle();

			EXPECT_FALSE(command->Waiting()) << methods[i] << refuse;
			EXPECT_FALSE(command->Failed()) << methods[i] << refuse;
			EXPECT_EQ(1, f.client->CompleteCount()) << methods[i] << refuse;
			EXPECT_EQ(0, f.client->GetCommandManager().GetActiveCommandCount()) << methods[i] << refuse;
			EXPECT_EQ(0u, f.db->DoubleConnects());
			EXPECT_EQ("K2", f.client->GetFolderSyncKeyByServerId("5"));
		}
	}
}

TEST_P(SyncUploadTest, PrimingAnsweredWithNothingEndsTheCommand)
{
	SyncFixture f(GetParam());
	SetUpUploading(f);
	f.AddLocal("created");

	TestSyncCommandPtr command = f.NewCommand("0");
	f.Start(command);
	command->ReplyBody(200, std::vector<unsigned char>());
	f.db->RunUntilIdle();

	// No key to go on with: one request, and nothing uploaded or marked.
	EXPECT_EQ(1u, command->Requests().size());
	EXPECT_FALSE(command->Failed());
	EXPECT_EQ(0u, f.db->CallCount("GetLocalChanges"));
	EXPECT_EQ(0u, f.db->CallCount("UpdateFolderUpsyncRev"));
	ExpectCompletedOnce(f);
}

// ---------------------------------------------------------------------------
// Class specifics
// ---------------------------------------------------------------------------

TEST(SyncUploadCalendarTest, EventIsEncodedForTheNegotiatedVersion)
{
	for (int old = 0; old < 2; ++old) {
		SyncFixture f("Calendar", old ? "14.1" : "16.1");
		SetUpUploading(f);
		const MojObject created = f.AddLocal("Review");

		TestSyncCommandPtr command = f.Sync("K1");

		const WbxmlNode* data = command->Request(0).AddData(IdOf(created));
		ASSERT_TRUE(data != NULL);
		EXPECT_EQ("Review", data->Text(EasTagCode::Calendar_Subject));
		EXPECT_EQ("20261228T120000Z", data->Text(EasTagCode::Calendar_StartTime));
		// From 16.0 the client sends no DtStamp (the server answers Status 6 to
		// an Add that has one) and names an Add by ClientUid.
		EXPECT_EQ(old != 0, data->Has(EasTagCode::Calendar_DtStamp));
		EXPECT_EQ(old == 0, data->Has(EasTagCode::Calendar_ClientUid));
	}
}

TEST(SyncUploadContactsTest, CollectionIsPrimedAgainWithSupportedOnce)
{
	SyncFixture f("Contacts");
	SetUpUploading(f);
	f.db->Merge(f.folderId, "{\"supportedSent\":false}");
	const MojObject created = f.AddLocal("Ann");

	TestSyncCommandPtr command = f.Sync("K7");

	// Primed before <Supported> was sent: SyncKey 0 again, with the list, and
	// only then the upload.
	ASSERT_EQ(2u, command->Requests().size());
	EXPECT_EQ("0", command->Request(0).syncKey);
	EXPECT_TRUE(command->Request(0).hasSupported);
	EXPECT_FALSE(command->Request(0).hasCommands);
	EXPECT_EQ("K1", command->Request(1).syncKey);
	EXPECT_FALSE(command->Request(1).hasSupported);
	ASSERT_EQ(1u, command->Request(1).adds.size());
	const WbxmlNode* data = command->Request(1).AddData(IdOf(created));
	ASSERT_TRUE(data != NULL);
	EXPECT_EQ("Ann", data->Text(EasTagCode::Contacts_FirstName));
	EXPECT_EQ("Tester", data->Text(EasTagCode::Contacts_LastName));
	bool sent = false;
	EXPECT_TRUE(f.db->Row(f.folderId).get("supportedSent", sent) && sent);
	ExpectCompletedOnce(f);

	TestSyncCommandPtr next = f.Sync("K2");
	ASSERT_EQ(1u, next->Requests().size());
	EXPECT_EQ("K2", next->Request(0).syncKey);
	EXPECT_FALSE(next->Request(0).hasSupported);
}

TEST(SyncUploadTasksTest, TaskIsEncodedWithItsFields)
{
	SyncFixture f("Tasks");
	SetUpUploading(f);
	const MojObject created = f.AddLocal("Buy milk");
	f.db->Merge(created, "{\"notes\":\"two litres\",\"priority\":1}");

	TestSyncCommandPtr command = f.Sync("K1");

	const WbxmlNode* data = command->Request(0).AddData(IdOf(created));
	ASSERT_TRUE(data != NULL);
	EXPECT_EQ("Buy milk", data->Text(EasTagCode::Tasks_Subject));
	EXPECT_EQ("two litres", data->Text(EasTagCode::AirSyncBase_Data));
	EXPECT_EQ("2", data->Text(EasTagCode::Tasks_Importance));
	EXPECT_EQ("0", data->Text(EasTagCode::Tasks_Complete));
	// Filed under the list and tied to the folder, without becoming an edit.
	EXPECT_EQ(IdOf(f.containerId), f.db->String(created, "taskListId"));
	EXPECT_EQ("folder-1", f.db->String(created, "folderId"));
}

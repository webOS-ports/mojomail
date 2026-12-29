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

// The download half of Sync, for every class: what a reply's Adds, Changes
// and Deletes do to the stored rows, the options a request asks with, and how
// the sync key travels.

#include <gtest/gtest.h>
#include "commands/SyncTestSupport.h"
#include "client/CommandManager.h"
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

// The only live row with this serverId; fails the test when it is not one.
MojObject RowByServerId(SyncFixture& f, const std::string& serverId)
{
	MojObject match;
	int count = 0;
	const std::vector<MojObject> rows = f.LiveRows();
	for (size_t i = 0; i < rows.size(); ++i) {
		MojString have;
		bool found = false;
		if (rows[i].get("serverId", have, found) == MojErrNone && found && serverId == have.data()) {
			match = rows[i];
			++count;
		}
	}
	EXPECT_EQ(1, count) << "rows with serverId " << serverId;
	return match;
}

MojObject IdByServerId(SyncFixture& f, const std::string& serverId)
{
	MojObject id;
	(void) RowByServerId(f, serverId).get("_id", id);
	return id;
}

void SetUpFolder(SyncFixture& f)
{
	f.AddFolder(0);
	f.AddContainer();
	f.MarkUploaded();
}

// A server with one reply to give; plain acceptance after it.
SyncServer Once(const SyncReply& reply)
{
	return [reply](const SyncRequest& request, size_t n) {
		return n == 0 ? reply : AcceptAll(request, n);
	};
}

class SyncDownloadTest : public ::testing::TestWithParam<const char*>
{
};

std::string ClassName(const ::testing::TestParamInfo<const char*>& info)
{
	return info.param;
}

INSTANTIATE_TEST_SUITE_P(All, SyncDownloadTest,
						 ::testing::Values("Calendar", "Contacts", "Tasks", "Email"), ClassName);

}  // namespace

TEST_P(SyncDownloadTest, ServerAddIsStoredInTheFolder)
{
	SyncFixture f(GetParam());
	SetUpFolder(f);

	TestSyncCommandPtr command = f.Sync("K1",
		Once(SyncReply().Key("K2").Add("s-new", Field(f.TitleTag(), "from the server"))));

	ASSERT_EQ(1u, f.LiveRows().size());
	const MojObject id = IdByServerId(f, "s-new");
	EXPECT_EQ("from the server", f.Title(id));
	EXPECT_EQ("folder-1", f.db->String(id, "folderId"));
	EXPECT_EQ("account-1", f.db->String(id, "accountId"));
	if (f.cls == "Calendar") {
		EXPECT_EQ(IdOf(f.containerId), f.db->String(id, "calendarId"));
	} else if (f.cls == "Tasks") {
		EXPECT_EQ(IdOf(f.containerId), f.db->String(id, "taskListId"));
	}
	EXPECT_EQ(1, f.client->CompleteCount());
	EXPECT_FALSE(command->Failed());

	// The new key is on the folder record and with the client.
	EXPECT_EQ("K2", f.db->String(f.folderId, "syncKey"));
	EXPECT_EQ("K2", f.client->GetFolderSyncKeyByServerId("5"));
	ASSERT_EQ(1u, command->GetAddedItems().size());
	EXPECT_EQ(0u, command->GetChangedItems().size());
	EXPECT_EQ("K2", command->GetNewSyncKey());
}

TEST_P(SyncDownloadTest, ItemSentAgainUpdatesItsRow)
{
	// A collection primed again sends every item as an Add once more.
	SyncFixture f(GetParam());
	SetUpFolder(f);
	const MojObject known = f.AddSynced("as stored", "s-known");
	f.MarkUploaded();

	f.Sync("K1", Once(SyncReply().Key("K2").Add("s-known", Field(f.TitleTag(), "as sent again"))));

	ASSERT_EQ(1u, f.LiveRows().size()) << "the item got a second row";
	EXPECT_EQ(0u, f.db->CallCount("PutItems"));
	EXPECT_EQ("as sent again", f.Title(known));
}

TEST_P(SyncDownloadTest, ServerChangeUpdatesItsRow)
{
	SyncFixture f(GetParam());
	SetUpFolder(f);
	const MojObject known = f.AddSynced("as stored", "s-known");
	f.AddSynced("another", "s-other");
	f.MarkUploaded();

	TestSyncCommandPtr command = f.Sync("K1",
		Once(SyncReply().Key("K2").Change("s-known", Field(f.TitleTag(), "changed there"))));

	EXPECT_EQ(2u, f.LiveRows().size());
	EXPECT_EQ("changed there", f.Title(known));
	EXPECT_EQ(1u, command->GetChangedItems().size());

	// The server's change is not sent back to it.
	if (f.cls != "Email") {
		TestSyncCommandPtr next = f.Sync("K2");
		EXPECT_FALSE(next->Request(0).hasCommands);
	}
}

TEST_P(SyncDownloadTest, ServerChangeWithoutARowIsIgnored)
{
	// Deleted on this side while the change was on its way. From 16.0 a
	// Change carries only what changed: stored, it would be a row with a
	// ServerId and little else.
	SyncFixture f(GetParam());
	SetUpFolder(f);
	f.AddSynced("known", "s-known");
	f.MarkUploaded();

	TestSyncCommandPtr command = f.Sync("K1",
		Once(SyncReply().Key("K2").Change("s-gone", Field(f.TitleTag(), "changed there"))));

	EXPECT_EQ(1u, f.LiveRows().size());
	EXPECT_EQ(0u, f.db->CallCount("PutItems"));
	EXPECT_EQ(0u, f.db->CallCount("MergeItems"));
	EXPECT_FALSE(command->Failed());
	EXPECT_EQ("K2", f.db->String(f.folderId, "syncKey"));
}

TEST_P(SyncDownloadTest, ServerDeleteRemovesItsRow)
{
	SyncFixture f(GetParam());
	SetUpFolder(f);
	const MojObject goes = f.AddSynced("goes", "s-goes");
	const MojObject stays = f.AddSynced("stays", "s-stays");
	f.MarkUploaded();

	TestSyncCommandPtr command = f.Sync("K1", Once(SyncReply().Key("K2").Delete("s-goes")));

	const std::vector<MojObject> rows = f.LiveRows();
	ASSERT_EQ(1u, rows.size());
	EXPECT_EQ("s-stays", f.db->String(stays, "serverId"));
	bool deleted = false;
	EXPECT_TRUE(f.db->Row(goes).get("_del", deleted) && deleted);
	ASSERT_EQ(1u, command->GetDeletedItems().size());
	EXPECT_EQ("s-goes", command->GetDeletedItems()[0]);
	MojString kind;
	bool found = false;
	EXPECT_EQ(MojErrNone, f.db->CallArgs("DeleteItemsByServerIds").get("kind", kind, found));
	EXPECT_STREQ(f.Kind(), kind.data());
}

TEST_P(SyncDownloadTest, ExistingRowsAreLookedUpPageByPage)
{
	SyncFixture f(GetParam());
	SetUpFolder(f);
	for (int i = 0; i < 5; ++i) {
		char title[16], serverId[16];
		snprintf(title, sizeof(title), "row %d", i);
		snprintf(serverId, sizeof(serverId), "s-%d", i);
		f.AddSynced(title, serverId);
	}
	f.MarkUploaded();
	f.db->SetPageLimit(2);

	// The last row is on the third page; without it the Add makes a sixth.
	f.Sync("K1", Once(SyncReply().Key("K2").Add("s-4", Field(f.TitleTag(), "sent again"))));

	EXPECT_EQ(3u, f.db->CallCount("GetItemsByServerIds"));
	EXPECT_EQ(5u, f.LiveRows().size());
	EXPECT_EQ("sent again", f.Title(IdByServerId(f, "s-4")));
	EXPECT_EQ(0u, f.db->DoubleConnects());
}

TEST_P(SyncDownloadTest, FailedLookupStoresTheItemsAnyway)
{
	{
		SyncFixture f(GetParam());
		SetUpFolder(f);
		f.db->FailNext("GetItemsByServerIds", MojErrInternal);
		f.Sync("K1", Once(SyncReply().Key("K2").Add("s-new", Field(f.TitleTag(), "new"))));
		EXPECT_EQ(1u, f.LiveRows().size());
		EXPECT_EQ(1, f.client->CompleteCount());
	}
	{
		SyncFixture f(GetParam());
		SetUpFolder(f);
		f.db->RefuseNext("GetItemsByServerIds", MojErrInternal);
		f.Sync("K1", Once(SyncReply().Key("K2").Add("s-new", Field(f.TitleTag(), "new"))));
		EXPECT_EQ(1u, f.LiveRows().size());
		EXPECT_EQ(1, f.client->CompleteCount());
	}
}

TEST_P(SyncDownloadTest, MoreAvailableQueuesTheNextWindow)
{
	SyncFixture f(GetParam());
	SetUpFolder(f);
	CommandManager& manager = f.client->GetCommandManager();
	ASSERT_EQ(0, manager.GetPendingCommandCount());

	TestSyncCommandPtr command = f.Sync("K1",
		Once(SyncReply().Key("K2").MoreAvailable().Add("s-1", Field(f.TitleTag(), "first window"))));

	EXPECT_TRUE(command->HasMoreAvailable());
	EXPECT_EQ(1u, command->Requests().size());
	// The client queues another Sync of the folder, from the new key.
	EXPECT_EQ(1, manager.GetPendingCommandCount());
	EXPECT_EQ("K2", f.client->GetFolderSyncKeyByServerId("5"));
	EXPECT_EQ(1, f.client->CompleteCount());
	EXPECT_EQ(1u, f.LiveRows().size());
}

TEST_P(SyncDownloadTest, ReplyWithoutChangesKeepsTheSyncKey)
{
	// Nothing changed: the server answers with an empty body and no key.
	SyncFixture f(GetParam());
	SetUpFolder(f);
	const MojInt64 before = f.Watermark();

	TestSyncCommandPtr command = f.NewCommand("K1");
	f.Start(command);
	command->ReplyBody(200, std::vector<unsigned char>());
	f.db->RunUntilIdle();

	EXPECT_FALSE(command->Failed());
	EXPECT_FALSE(command->HasMoreAvailable());
	EXPECT_EQ("K1", f.client->GetFolderSyncKeyByServerId("5"));
	EXPECT_EQ("K1", f.db->String(f.folderId, "syncKey"));
	EXPECT_EQ(0, f.client->GetCommandManager().GetPendingCommandCount());
	EXPECT_EQ(1, f.client->CompleteCount());
	if (f.cls != "Email") {
		// The watermark is stored all the same (nothing to step over).
		EXPECT_GE(f.Watermark(), before);
		EXPECT_EQ(1u, f.db->CallCount("UpdateFolderUpsyncRev"));
	}
}

TEST_P(SyncDownloadTest, PrimingIsFollowedByTheRealSync)
{
	SyncFixture f(GetParam());
	SetUpFolder(f);

	TestSyncCommandPtr command = f.Sync("0", [&](const SyncRequest& request, size_t n) {
		SyncReply reply = AcceptAll(request, n);
		if (request.syncKey != "0") {
			reply.Add("s-1", Field(f.TitleTag(), "first item"));
		}
		return reply;
	});

	ASSERT_EQ(2u, command->Requests().size());
	EXPECT_EQ("0", command->Request(0).syncKey);
	EXPECT_FALSE(command->Request(0).root.Has(EasTagCode::AirSync_GetChanges));
	EXPECT_FALSE(command->Request(0).root.Has(EasTagCode::AirSync_WindowSize));
	EXPECT_EQ("K1", command->Request(1).syncKey);
	EXPECT_EQ("1", command->Request(1).root.Text(EasTagCode::AirSync_GetChanges));
	// The class is not sent from 14.0 on: Exchange 16.1 answers Status 4 to it.
	EXPECT_FALSE(command->Request(1).root.Has(EasTagCode::AirSync_Class));
	EXPECT_EQ(1u, f.LiveRows().size());
	EXPECT_EQ("K2", f.db->String(f.folderId, "syncKey"));
	EXPECT_EQ(1, f.client->CompleteCount());
}

TEST_P(SyncDownloadTest, StatusesThatDoNotEndTheSync)
{
	// 7 (conflict), 8 (object not found) and a status we do not know: the
	// reply is still stored.
	const int statuses[] = { 7, 8, 9 };
	for (size_t i = 0; i < 3; ++i) {
		SyncFixture f(GetParam());
		SetUpFolder(f);
		TestSyncCommandPtr command = f.Sync("K1",
			Once(SyncReply().Status(statuses[i]).Key("K2").Add("s-1", Field(f.TitleTag(), "item"))));
		EXPECT_FALSE(command->Failed()) << statuses[i];
		EXPECT_EQ(1u, f.LiveRows().size()) << statuses[i];
		EXPECT_EQ(1, f.client->CompleteCount());
	}
}

TEST_P(SyncDownloadTest, FolderHierarchyChangeAsksForAFolderSync)
{
	SyncFixture f(GetParam());
	SetUpFolder(f);

	TestSyncCommandPtr command = f.Sync("K1", Once(SyncReply().Status(12)));

	EXPECT_EQ(1, command->Failures());
	EXPECT_EQ("Folder hierarchy changed", command->FailureText());
	EXPECT_EQ(EasClient::State_FolderSyncing, f.client->GetState());
	// The FolderSync command, waiting in the paused manager.
	EXPECT_EQ(1, f.client->GetCommandManager().GetPendingCommandCount());
	EXPECT_EQ(1, f.client->CompleteCount());
	EXPECT_EQ(0, f.client->GetCommandManager().GetActiveCommandCount());
}

TEST_P(SyncDownloadTest, WithoutADatabaseTheClientStillHearsOfTheSync)
{
	const boost::shared_ptr<DatabaseInterface> none;
	MojString accountId;
	(void) accountId.assign("account-1");
	MojRefCountedPtr<MockEasClient> client(new MockEasClient(MojObject(accountId), none, "16.1"));
	client->SetState(EasClient::State_Idle);
	MojString folderId;
	(void) folderId.assign("folder-1");
	TestSyncCommandPtr command(new TestSyncCommand(*client, MojObject(folderId)));
	command->SetFolderServerId("5");
	command->SetCollectionClass(GetParam());
	command->SetSyncKey("K1");

	client->GetCommandManager().RunCommand(CommandManager::CommandPtr(command.get()));
	ASSERT_EQ(1u, command->Requests().size());
	EXPECT_FALSE(command->Request(0).hasCommands);
	command->Reply(SyncReply().Key("K2").Add("s-1", SyncReply::Fields()).Delete("s-2"));

	EXPECT_FALSE(command->Failed());
	EXPECT_EQ(1, client->CompleteCount());
	EXPECT_EQ(1u, command->GetAddedItems().size());
	EXPECT_EQ(1u, command->GetDeletedItems().size());
}

// ---------------------------------------------------------------------------
// Options
// ---------------------------------------------------------------------------

TEST(SyncOptionsTest, FilterTypeIsLegalForTheClass)
{
	struct { const char* cls; SyncCommand::FilterType set; const char* sent; } const cases[] = {
		{ "Email",    SyncCommand::Filter_3Days,  "2" },
		{ "Email",    SyncCommand::Filter_1Month, "5" },
		{ "Email",    SyncCommand::Filter_All,    "" },
		// Calendar takes no window shorter than two weeks.
		{ "Calendar", SyncCommand::Filter_1Day,   "" },
		{ "Calendar", SyncCommand::Filter_3Days,  "" },
		{ "Calendar", SyncCommand::Filter_1Week,  "" },
		{ "Calendar", SyncCommand::Filter_2Weeks, "4" },
		{ "Calendar", SyncCommand::Filter_6Months, "7" },
		// Contacts and tasks take none at all.
		{ "Contacts", SyncCommand::Filter_1Month, "" },
		{ "Tasks",    SyncCommand::Filter_1Month, "" },
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		SyncFixture f(cases[i].cls);
		SetUpFolder(f);
		TestSyncCommandPtr command = f.NewCommand("K1");
		command->SetFilterType(cases[i].set);
		f.Start(command);
		ASSERT_EQ(1u, command->Requests().size());
		const WbxmlNode* options = command->Request(0).root.Find(EasTagCode::AirSync_Options);
		ASSERT_TRUE(options != NULL);
		EXPECT_EQ(cases[i].sent[0] != 0, options->Has(EasTagCode::AirSync_FilterType)) << i;
		EXPECT_EQ(cases[i].sent, options->Text(EasTagCode::AirSync_FilterType)) << i;
		f.Drive(command, AcceptAll);
	}
}

TEST(SyncOptionsTest, RequestCarriesTheCommandsSettings)
{
	SyncFixture f("Email");
	SetUpFolder(f);
	TestSyncCommandPtr command = f.NewCommand("K1");
	f.Start(command);
	const WbxmlNode& defaults = command->Request(0).root;
	EXPECT_EQ("1", defaults.Text(EasTagCode::AirSync_GetChanges));
	EXPECT_EQ("25", defaults.Text(EasTagCode::AirSync_WindowSize));
	EXPECT_EQ("2", defaults.Text(EasTagCode::AirSyncBase_Type));		// HTML
	EXPECT_EQ("32768", defaults.Text(EasTagCode::AirSyncBase_TruncationSize));
	f.Drive(command, AcceptAll);

	command = f.NewCommand("K2");
	command->SetGetChanges(false);
	command->SetWindowSize(100);
	command->SetBodyType(SyncCommand::Body_PlainText);
	command->SetTruncationSize(512);
	f.Start(command);
	const WbxmlNode& set = command->Request(0).root;
	EXPECT_FALSE(set.Has(EasTagCode::AirSync_GetChanges));
	EXPECT_EQ("100", set.Text(EasTagCode::AirSync_WindowSize));
	EXPECT_EQ("1", set.Text(EasTagCode::AirSyncBase_Type));
	EXPECT_EQ("512", set.Text(EasTagCode::AirSyncBase_TruncationSize));
	f.Drive(command, AcceptAll);
}

TEST(SyncOptionsTest, SyncWindowDaysBecomeAFilterType)
{
	EXPECT_EQ(SyncCommand::Filter_All, SyncCommand::FilterTypeForDays(0));
	EXPECT_EQ(SyncCommand::Filter_All, SyncCommand::FilterTypeForDays(-1));
	EXPECT_EQ(SyncCommand::Filter_1Day, SyncCommand::FilterTypeForDays(1));
	EXPECT_EQ(SyncCommand::Filter_3Days, SyncCommand::FilterTypeForDays(3));
	EXPECT_EQ(SyncCommand::Filter_1Week, SyncCommand::FilterTypeForDays(7));
	EXPECT_EQ(SyncCommand::Filter_2Weeks, SyncCommand::FilterTypeForDays(14));
	EXPECT_EQ(SyncCommand::Filter_1Month, SyncCommand::FilterTypeForDays(30));
	// Never less than was asked for.
	EXPECT_EQ(SyncCommand::Filter_1Week, SyncCommand::FilterTypeForDays(4));
	EXPECT_EQ(SyncCommand::Filter_3Months, SyncCommand::FilterTypeForDays(90));
	EXPECT_EQ(SyncCommand::Filter_6Months, SyncCommand::FilterTypeForDays(365));
}

// ---------------------------------------------------------------------------
// Class specifics
// ---------------------------------------------------------------------------

TEST(SyncDownloadEmailTest, MessageIsStoredWithItsHeadersAndAttachments)
{
	SyncFixture f("Email");
	SetUpFolder(f);
	const MojObject known = f.AddSynced("Known", "5:1");

	const SyncReply::AppData message = [](WbxmlEncoder& e) {
		e.Text(EasTagCode::Email_Subject, "Minutes");
		e.Text(EasTagCode::Email_From, "\"Ann Lee\" <ann@example.com>");
		e.Text(EasTagCode::Email_To, "bob@example.com, carol@example.com");
		e.Text(EasTagCode::Email_CC, "dave@example.com");
		e.Text(EasTagCode::Email_DateReceived, "2026-12-27T10:00:00.000Z");
		e.Text(EasTagCode::Email_Read, "0");
		e.Text(EasTagCode::Email_Importance, "2");
		e.Text(EasTagCode::Email_MessageClass, "IPM.Note");
		// No body: it would be written under /var/lib/mojomail-eas.
		e.StartTag(EasTagCode::AirSyncBase_Attachments);
		e.StartTag(EasTagCode::AirSyncBase_Attachment);
		e.Text(EasTagCode::AirSyncBase_DisplayName, "minutes.pdf");
		e.Text(EasTagCode::AirSyncBase_FileReference, "5%3a2%3a0");
		e.Text(EasTagCode::AirSyncBase_Method, "1");
		e.Text(EasTagCode::AirSyncBase_EstimatedDataSize, "4096");
		e.Text(EasTagCode::AirSyncBase_ContentType, "application/pdf");
		e.EndTag(EasTagCode::AirSyncBase_Attachment);
		e.StartTag(EasTagCode::AirSyncBase_Attachment);
		e.Text(EasTagCode::AirSyncBase_DisplayName, "logo.png");
		e.Text(EasTagCode::AirSyncBase_FileReference, "5%3a2%3a1");
		e.Text(EasTagCode::AirSyncBase_ContentId, "logo@example.com");
		e.Text(EasTagCode::AirSyncBase_IsInline, "1");
		e.EndTag(EasTagCode::AirSyncBase_Attachment);
		e.EndTag(EasTagCode::AirSyncBase_Attachments);
	};

	TestSyncCommandPtr command = f.Sync("K1", Once(
		SyncReply().Key("K2").Add("5:2", message).Change("5:1", Field(EasTagCode::Email_Read, "1"))));

	ASSERT_EQ(2u, f.LiveRows().size());
	const MojObject row = RowByServerId(f, "5:2");
	MojString text;
	bool found = false;
	EXPECT_EQ(MojErrNone, row.get("subject", text, found));
	EXPECT_STREQ("Minutes", text.data());
	EXPECT_EQ(MojErrNone, row.get("_kind", text, found));
	EXPECT_STREQ(kEmailKind, text.data());
	EXPECT_EQ(MojErrNone, row.get("priority", text, found));
	EXPECT_STREQ("high", text.data());
	MojObject flags;
	bool read = true;
	ASSERT_TRUE(row.get("flags", flags));
	EXPECT_TRUE(flags.get("read", read));
	EXPECT_FALSE(read);
	MojObject to;
	ASSERT_TRUE(row.get("to", to));
	EXPECT_EQ(2u, to.size());

	// One part per attachment: named, typed, and with the reference it is
	// fetched by.
	MojObject parts;
	ASSERT_TRUE(row.get("parts", parts));
	ASSERT_EQ(2u, parts.size());
	MojObject part;
	ASSERT_TRUE(parts.at(0, part));
	EXPECT_EQ(MojErrNone, part.get("_id", text, found));
	EXPECT_STREQ("5:2_0", text.data());
	EXPECT_EQ(MojErrNone, part.get("type", text, found));
	EXPECT_STREQ("attachment", text.data());
	EXPECT_EQ(MojErrNone, part.get("name", text, found));
	EXPECT_STREQ("minutes.pdf", text.data());
	EXPECT_EQ(MojErrNone, part.get("mimeType", text, found));
	EXPECT_STREQ("application/pdf", text.data());
	EXPECT_EQ(MojErrNone, part.get("section", text, found));
	EXPECT_STREQ("5%3a2%3a0", text.data());
	MojInt64 size = 0;
	EXPECT_TRUE(part.get("estimatedSize", size));
	EXPECT_EQ(4096, size);
	ASSERT_TRUE(parts.at(1, part));
	EXPECT_EQ(MojErrNone, part.get("type", text, found));
	EXPECT_STREQ("inline", text.data());
	EXPECT_EQ(MojErrNone, part.get("contentId", text, found));
	EXPECT_STREQ("logo@example.com", text.data());
	EXPECT_EQ(MojErrNone, part.get("mimeType", text, found));
	EXPECT_STREQ("application/octet-stream", text.data());

	// The Change flips the flag and leaves the rest of the row.
	const MojObject changed = f.db->Row(known);
	ASSERT_TRUE(changed.get("flags", flags));
	EXPECT_TRUE(flags.get("read", read));
	EXPECT_TRUE(read);
	EXPECT_EQ("Known", f.Title(known));
	EXPECT_EQ(1, f.client->CompleteCount());
}

// A reminder of 0 minutes is one at the start time; a Reminder that is empty
// or no number is none. And a body that comes as HTML is stored as text.
TEST(SyncDownloadCalendarTest, ReminderAtStartTimeAndHtmlBody)
{
	SyncFixture f("Calendar");
	f.AddFolder(-1);

	const SyncReply::AppData html = [](WbxmlEncoder& e) {
		e.Text(EasTagCode::Calendar_Subject, "At start");
		e.Text(EasTagCode::Calendar_Reminder, "0");
		e.StartTag(EasTagCode::AirSyncBase_Body);
		e.Text(EasTagCode::AirSyncBase_Type, "2");
		e.Text(EasTagCode::AirSyncBase_Data, "<html><body><p>Agenda</p><p>Room&nbsp;A</p></body></html>");
		e.EndTag(EasTagCode::AirSyncBase_Body);
	};
	f.Sync("K1", Once(SyncReply().Key("K2").Add("s-1", html)
									 .Add("s-2", Field(EasTagCode::Calendar_Subject, "Junk")
											   + Field(EasTagCode::Calendar_Reminder, "soon"))
									 .Add("s-3", Field(EasTagCode::Calendar_Subject, "None"))));

	const MojObject row = RowByServerId(f, "s-1");
	MojObject id;
	ASSERT_TRUE(row.get("_id", id));
	EXPECT_EQ("Agenda\nRoom A", f.db->String(id, "note"));
	MojObject alarms, alarm, trigger;
	ASSERT_TRUE(row.get("alarm", alarms) && alarms.at(0, alarm) && alarm.get("alarmTrigger", trigger));
	MojString value;
	bool found = false;
	ASSERT_EQ(MojErrNone, trigger.get("value", value, found));
	EXPECT_STREQ("-PT0M", value.data());

	EXPECT_FALSE(RowByServerId(f, "s-2").contains("alarm"));
	EXPECT_FALSE(RowByServerId(f, "s-3").contains("alarm"));
}

TEST(SyncDownloadCalendarTest, EventIsStoredUnderTheAccountsCalendar)
{
	SyncFixture f("Calendar");
	f.AddFolder(-1);		// first sync: no calendar record yet

	const SyncReply::AppData event = [](WbxmlEncoder& e) {
		e.Text(EasTagCode::Calendar_Subject, "Planning");
		e.Text(EasTagCode::Calendar_StartTime, "20261228T120000Z");
		e.Text(EasTagCode::Calendar_EndTime, "20261228T130000Z");
		e.Text(EasTagCode::Calendar_AllDayEvent, "0");
		e.Text(EasTagCode::Calendar_BusyStatus, "2");
		e.Text(EasTagCode::Calendar_Sensitivity, "0");
		e.Text(EasTagCode::Calendar_OrganizerEmail, "ann@example.com");
		e.Text(EasTagCode::Calendar_OrganizerName, "Ann Lee");
		e.Text(EasTagCode::Calendar_UID, "uid-1");
		e.Text(EasTagCode::Calendar_Reminder, "15");
		// 16.x: the location is an AirSyncBase container.
		e.StartTag(EasTagCode::AirSyncBase_Location);
		e.Text(EasTagCode::AirSyncBase_DisplayName, "Room A");
		e.EndTag(EasTagCode::AirSyncBase_Location);
		e.StartTag(EasTagCode::Calendar_Recurrence);
		e.Text(EasTagCode::Calendar_RecurrenceType, "1");
		e.Text(EasTagCode::Calendar_RecurrenceInterval, "2");
		e.Text(EasTagCode::Calendar_RecurrenceOccurrences, "5");
		e.Text(EasTagCode::Calendar_RecurrenceDayOfWeek, "2");
		e.Text(EasTagCode::Calendar_RecurrenceDayOfMonth, "28");
		e.Text(EasTagCode::Calendar_RecurrenceMonthOfYear, "12");
		e.Text(EasTagCode::Calendar_RecurrenceUntil, "20270301T000000Z");
		e.EndTag(EasTagCode::Calendar_Recurrence);
		e.StartTag(EasTagCode::Calendar_Attendees);
		e.StartTag(EasTagCode::Calendar_Attendee);
		e.Text(EasTagCode::Calendar_AttendeeEmail, "bob@example.com");
		e.Text(EasTagCode::Calendar_AttendeeName, "Bob");
		e.Text(EasTagCode::Calendar_AttendeeStatus, "3");
		e.Text(EasTagCode::Calendar_AttendeeType, "1");
		e.EndTag(EasTagCode::Calendar_Attendee);
		e.EndTag(EasTagCode::Calendar_Attendees);
		e.StartTag(EasTagCode::AirSyncBase_Body);
		e.Text(EasTagCode::AirSyncBase_Type, "1");
		e.Text(EasTagCode::AirSyncBase_EstimatedDataSize, "12");
		e.Text(EasTagCode::AirSyncBase_Truncated, "0");
		e.Text(EasTagCode::AirSyncBase_Data, "bring laptop");
		e.EndTag(EasTagCode::AirSyncBase_Body);
		e.StartTag(EasTagCode::Calendar_Categories);
		e.Text(EasTagCode::Calendar_Category, "Work");
		e.Text(EasTagCode::Calendar_Category, "Q1");
		e.EndTag(EasTagCode::Calendar_Categories);
	};

	f.Sync("K1", Once(SyncReply().Key("K2").Add("s-1", event)
									 .Add("s-2", Field(EasTagCode::Calendar_Subject, "Second")
											   + Field(EasTagCode::Calendar_Location, "Room B"))));

	// The calendar is made for the account, visible, and remembered.
	const std::vector<MojObject> calendars = f.db->Rows("com.palm.calendar.eas:1");
	ASSERT_EQ(1u, calendars.size());
	MojObject calendarId;
	ASSERT_TRUE(calendars[0].get("_id", calendarId));
	bool visible = false;
	EXPECT_TRUE(calendars[0].get("visible", visible) && visible);
	ASSERT_TRUE(f.client->HasCachedCalendarId());
	EXPECT_EQ(IdOf(calendarId), IdOf(f.client->CachedCalendarId()));

	ASSERT_EQ(2u, f.LiveRows().size());
	const MojObject row = RowByServerId(f, "s-1");
	MojObject id;
	ASSERT_TRUE(row.get("_id", id));
	EXPECT_EQ(IdOf(calendarId), f.db->String(id, "calendarId"));
	EXPECT_EQ("Planning", f.db->String(id, "subject"));
	EXPECT_EQ("Room A", f.db->String(id, "location"));
	EXPECT_EQ("uid-1", f.db->String(id, "icalUid"));
	EXPECT_EQ("bring laptop", f.db->String(id, "note"));
	EXPECT_EQ(1798459200000LL, f.db->Int(id, "dtstart"));
	EXPECT_TRUE(row.contains("rrule"));
	EXPECT_TRUE(row.contains("alarm"));
	MojObject list;
	ASSERT_TRUE(row.get("attendees", list));
	EXPECT_EQ(1u, list.size());
	ASSERT_TRUE(row.get("categories", list));
	EXPECT_EQ(2u, list.size());
	// Nothing of the first item leaks into the second.
	const MojObject second = RowByServerId(f, "s-2");
	EXPECT_FALSE(second.contains("rrule"));
	EXPECT_FALSE(second.contains("attendees"));
	EXPECT_FALSE(second.contains("categories"));
	ASSERT_TRUE(second.get("_id", id));
	EXPECT_EQ("Room B", f.db->String(id, "location"));

	// The next command takes the calendar from the client, and the folder
	// has its watermark: a row the Calendar app adds now is uploaded. (Two
	// lookups so far: before the request, for the upload, and to store.)
	EXPECT_EQ(2u, f.db->CallCount("GetCalendar"));
	EXPECT_EQ(f.db->MaxOf(kEventKind, "upsyncRev"), f.Watermark());
	f.containerId = calendarId;
	const MojObject created = f.AddLocal("made in the app");
	TestSyncCommandPtr next = f.Sync("K2");
	EXPECT_EQ(2u, f.db->CallCount("GetCalendar"));
	ASSERT_EQ(1u, next->Request(0).adds.size());
	EXPECT_EQ(IdOf(created), next->Request(0).adds[0]);

	// So does a command that only downloads.
	SyncFixture other("Calendar");
	other.AddFolder(-1);
	other.client->SetCachedCalendarId(calendarId);
	other.Sync("K1", Once(SyncReply().Key("K2").Add("s-9", Field(EasTagCode::Calendar_Subject, "x"))));
	EXPECT_EQ(0u, other.db->CallCount("GetCalendar"));
	EXPECT_EQ(0u, other.db->Rows("com.palm.calendar.eas:1").size());
	EXPECT_EQ(IdOf(calendarId), other.db->String(IdByServerId(other, "s-9"), "calendarId"));
}

TEST(SyncDownloadCalendarTest, EventsAreStoredWhenTheCalendarCannotBeResolved)
{
	const char* const failing[] = { "GetCalendar", "PutItems" };
	for (size_t i = 0; i < 2; ++i) {
		for (int refuse = 0; refuse < 2; ++refuse) {
			SyncFixture f("Calendar");
			f.AddFolder(-1);
			// When the reply is there: the lookup that is made to store it.
			f.Sync("K1", [&](const SyncRequest&, size_t) {
				if (refuse) {
					f.db->RefuseNext(failing[i], MojErrInternal);
				} else {
					f.db->FailNext(failing[i], MojErrInternal);
				}
				return SyncReply().Key("K2").Add("s-1", Field(EasTagCode::Calendar_Subject, "x"));
			});
			EXPECT_EQ(1u, f.LiveRows().size()) << failing[i] << refuse;
			EXPECT_FALSE(RowByServerId(f, "s-1").contains("calendarId"));
			EXPECT_EQ(1, f.client->CompleteCount());
		}
	}
}

TEST(SyncDownloadTasksTest, TaskIsStoredUnderTheAccountsTaskList)
{
	SyncFixture f("Tasks");
	f.AddFolder(-1);

	const SyncReply::AppData task = [](WbxmlEncoder& e) {
		e.Text(EasTagCode::Tasks_Subject, "Buy milk");
		e.Text(EasTagCode::Tasks_Importance, "2");
		e.Text(EasTagCode::Tasks_Complete, "1");
		e.Text(EasTagCode::Tasks_DateCompleted, "2026-12-27T09:00:00.000Z");
		e.Text(EasTagCode::Tasks_UtcDueDate, "2026-12-28T00:00:00.000Z");
		e.Text(EasTagCode::Tasks_UtcStartDate, "2026-12-26T00:00:00.000Z");
		e.Text(EasTagCode::Tasks_Sensitivity, "2");
		e.Text(EasTagCode::Tasks_ReminderSet, "1");
		e.Text(EasTagCode::Tasks_ReminderTime, "2026-12-27T08:00:00.000Z");
		e.StartTag(EasTagCode::AirSyncBase_Body);
		e.Text(EasTagCode::AirSyncBase_Type, "1");
		e.Text(EasTagCode::AirSyncBase_Data, "two litres");
		e.EndTag(EasTagCode::AirSyncBase_Body);
		e.StartTag(EasTagCode::Tasks_Categories);
		e.Text(EasTagCode::Tasks_Category, "Home");
		e.EndTag(EasTagCode::Tasks_Categories);
	};

	f.Sync("K1", Once(SyncReply().Key("K2").Add("s-1", task)));

	const std::vector<MojObject> lists = f.db->Rows("com.palm.tasklist.eas:1");
	ASSERT_EQ(1u, lists.size());
	MojObject listId;
	ASSERT_TRUE(lists[0].get("_id", listId));
	EXPECT_EQ("account-1", f.db->String(listId, "accountId"));

	ASSERT_EQ(1u, f.LiveRows().size());
	const MojObject row = RowByServerId(f, "s-1");
	MojObject id;
	ASSERT_TRUE(row.get("_id", id));
	EXPECT_EQ(IdOf(listId), f.db->String(id, "taskListId"));
	EXPECT_EQ("Buy milk", f.db->String(id, "subject"));
	EXPECT_EQ(1, f.db->Int(id, "priority"));		// High
	bool completed = false;
	EXPECT_TRUE(row.get("completed", completed) && completed);
	EXPECT_EQ("private", f.db->String(id, "privacy"));
	EXPECT_EQ("two litres", f.db->String(id, "notes"));
	MojObject categories;
	ASSERT_TRUE(row.get("categories", categories));
	EXPECT_EQ(1u, categories.size());

	// The next sync finds the list instead of making a second one, and
	// looks the stored tasks up by it (the kind has no folderId index).
	f.db->ClearCalls();
	f.Sync("K2", Once(SyncReply().Key("K3").Add("s-1", Field(EasTagCode::Tasks_Subject, "Buy oat milk"))));
	EXPECT_EQ(1u, f.db->Rows("com.palm.tasklist.eas:1").size());
	EXPECT_EQ(1u, f.LiveRows().size());
	EXPECT_EQ("Buy oat milk", f.db->String(id, "subject"));
	MojString scope;
	bool found = false;
	EXPECT_EQ(MojErrNone, f.db->CallArgs("GetItemsByServerIds").get("scopeProp", scope, found));
	EXPECT_STREQ("taskListId", scope.data());
}

TEST(SyncDownloadTasksTest, TasksAreStoredWhenTheListCannotBeResolved)
{
	const char* const failing[] = { "GetTaskList", "PutItems" };
	for (size_t i = 0; i < 2; ++i) {
		for (int refuse = 0; refuse < 2; ++refuse) {
			SyncFixture f("Tasks");
			f.AddFolder(-1);
			// When the reply is there: the lookup that is made to store it.
			f.Sync("K1", [&](const SyncRequest&, size_t) {
				if (refuse) {
					f.db->RefuseNext(failing[i], MojErrInternal);
				} else {
					f.db->FailNext(failing[i], MojErrInternal);
				}
				return SyncReply().Key("K2").Add("s-1", Field(EasTagCode::Tasks_Subject, "x"));
			});
			EXPECT_EQ(1u, f.LiveRows().size()) << failing[i] << refuse;
			EXPECT_FALSE(RowByServerId(f, "s-1").contains("taskListId"));
			EXPECT_EQ(1, f.client->CompleteCount());
		}
	}
}

TEST(SyncDownloadContactsTest, ContactIsStoredWithItsFields)
{
	SyncFixture f("Contacts");
	SetUpFolder(f);

	const SyncReply::AppData contact = [](WbxmlEncoder& e) {
		e.Text(EasTagCode::Contacts_FirstName, "Ann");
		e.Text(EasTagCode::Contacts_LastName, "Lee");
		e.Text(EasTagCode::Contacts_MiddleName, "M");
		e.Text(EasTagCode::Contacts2_NickName, "Annie");
		e.Text(EasTagCode::Contacts_MobilePhoneNumber, "+31 6 1234 5678");
		e.Text(EasTagCode::Contacts_BusinessPhoneNumber, "+31 20 123 4567");
		e.Text(EasTagCode::Contacts_HomePhoneNumber, "+31 10 123 4567");
		e.Text(EasTagCode::Contacts_Email1Address, "ann@example.com");
		e.Text(EasTagCode::Contacts_Email2Address, "ann@example.org");
		e.Text(EasTagCode::Contacts_HomeStreet, "Kade 1");
		e.Text(EasTagCode::Contacts_HomeCity, "Rotterdam");
		e.Text(EasTagCode::Contacts_HomePostalCode, "3011 AA");
		e.Text(EasTagCode::Contacts_HomeCountry, "NL");
		e.Text(EasTagCode::Contacts_BusinessStreet, "Plein 2");
		e.Text(EasTagCode::Contacts_BusinessCity, "Amsterdam");
		e.Text(EasTagCode::Contacts_CompanyName, "Example BV");
		e.Text(EasTagCode::Contacts_Department, "R&D");
		e.Text(EasTagCode::Contacts_JobTitle, "Engineer");
		e.Text(EasTagCode::Contacts_Birthday, "1980-01-02T00:00:00.000Z");
		e.Text(EasTagCode::Contacts_Title, "Dr");
		e.Text(EasTagCode::Contacts_Suffix, "PhD");
		e.Text(EasTagCode::Contacts_Home2PhoneNumber, "+31 10 000 0002");
		e.Text(EasTagCode::Contacts_Business2PhoneNumber, "+31 20 000 0002");
		e.Text(EasTagCode::Contacts_CarPhoneNumber, "+31 6 0000 0003");
		e.Text(EasTagCode::Contacts_HomeFaxNumber, "+31 10 000 0004");
		e.Text(EasTagCode::Contacts_BusinessFaxNumber, "+31 20 000 0005");
		e.Text(EasTagCode::Contacts_PagerNumber, "+31 6 0000 0006");
		e.Text(EasTagCode::Contacts_AssistantPhoneNumber, "+31 20 000 0007");
		e.Text(EasTagCode::Contacts_RadioPhoneNumber, "+31 6 0000 0008");
		e.Text(EasTagCode::Contacts2_CompanyMainPhone, "+31 20 000 0009");
		e.Text(EasTagCode::Contacts_Email3Address, "ann@example.net");
		e.Text(EasTagCode::Contacts_HomeState, "ZH");
		e.Text(EasTagCode::Contacts_BusinessState, "NH");
		e.Text(EasTagCode::Contacts_BusinessPostalCode, "1012 AB");
		e.Text(EasTagCode::Contacts_BusinessCountry, "NL");
		e.Text(EasTagCode::Contacts_OfficeLocation, "2.14");
		e.StartTag(EasTagCode::AirSyncBase_Body);
		e.Text(EasTagCode::AirSyncBase_Type, "1");
		e.Text(EasTagCode::AirSyncBase_Data, "met at the conference");
		e.EndTag(EasTagCode::AirSyncBase_Body);
	};

	f.Sync("K1", Once(SyncReply().Key("K2").Add("s-1", contact)));

	ASSERT_EQ(1u, f.LiveRows().size());
	const MojObject row = RowByServerId(f, "s-1");
	MojObject id;
	ASSERT_TRUE(row.get("_id", id));
	EXPECT_EQ("Ann", f.Title(id));
	EXPECT_EQ("folder-1", f.db->String(id, "folderId"));
	MojObject list;
	// Every number and address the server sent is kept.
	ASSERT_TRUE(row.get("phoneNumbers", list));
	EXPECT_EQ(12u, list.size());
	ASSERT_TRUE(row.get("emails", list));
	EXPECT_EQ(3u, list.size());
	EXPECT_EQ("met at the conference", f.db->String(id, "note"));
	ASSERT_TRUE(row.get("addresses", list));
	EXPECT_EQ(2u, list.size());
	ASSERT_TRUE(row.get("organizations", list));
	EXPECT_EQ(1u, list.size());

	// A contact that came from the server is not uploaded back.
	TestSyncCommandPtr next = f.Sync("K2");
	EXPECT_FALSE(next->Request(0).hasCommands);
}

TEST(SyncDownloadNotesTest, ClassWithoutAKindIsNotLookedUpOrDeleted)
{
	// Nothing queues a Notes sync; if one runs, it must not query or delete
	// rows of another kind.
	SyncFixture f("Notes");
	f.AddFolder(0, 10);

	TestSyncCommandPtr command = f.Sync("K1",
		Once(SyncReply().Key("K2").Add("n-1", SyncReply::Fields()).Delete("n-2")));

	EXPECT_FALSE(command->Request(0).root.Has(EasTagCode::AirSync_FilterType));
	EXPECT_EQ(0u, f.db->CallCount("GetItemsByServerIds"));
	EXPECT_EQ(0u, f.db->CallCount("DeleteItemsByServerIds"));
	EXPECT_EQ(1u, command->GetAddedItems().size());
	EXPECT_FALSE(command->Failed());
	EXPECT_EQ(1, f.client->CompleteCount());
}

TEST_P(SyncDownloadTest, LookupFailingHalfWayStillStoresTheReply)
{
	SyncFixture f(GetParam());
	SetUpFolder(f);
	for (int i = 0; i < 5; ++i) {
		char serverId[16];
		snprintf(serverId, sizeof(serverId), "s-%d", i);
		f.AddSynced("row", serverId);
	}
	f.MarkUploaded();
	f.db->SetPageLimit(2);

	TestSyncCommandPtr command = f.NewCommand("K1");
	f.Start(command);
	command->Reply(SyncReply().Key("K2").Add("s-0", Field(f.TitleTag(), "sent again")));
	// The first page is asked for; the second cannot be.
	while (f.db->CallCount("GetItemsByServerIds") < 1 && f.db->Pump()) {
	}
	f.db->RefuseNext("GetItemsByServerIds", MojErrInternal);
	f.db->RunUntilIdle();

	EXPECT_EQ("sent again", f.Title(IdByServerId(f, "s-0")));
	EXPECT_EQ(5u, f.LiveRows().size());
	EXPECT_FALSE(command->Failed());
	EXPECT_EQ(1, f.client->CompleteCount());
	EXPECT_EQ(0u, f.db->DoubleConnects());
}

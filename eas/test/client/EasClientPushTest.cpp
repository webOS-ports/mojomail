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


// Push: the Ping an idle client in push mode keeps out, what each answer to
// it leads to, how it makes way for other commands, and how a Ping that fails
// or is answered at once is kept from going round in a loop. Most of it runs
// on commands the test answers (see TestEasClient.h); the last part sends
// real Pings to a server inside the test, to stop them on the wire.

#include <gtest/gtest.h>
#include "client/TestEasClient.h"
#include "dispatcher/LoopbackServer.h"
#include "wbxml/WbxmlEncoder.h"
#include <glib.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

// A command that says when it ran and ends when the test ends it.
class HeldCommand : public EasCommand
{
public:
	explicit HeldCommand(EasClient& client)
	: EasCommand(client, EasCommandType::Settings), ran(false) {}

	virtual void Run() { ran = true; }

	bool ran;
};

typedef MojRefCountedPtr<HeldCommand> HeldCommandPtr;

HeldCommandPtr QueueHeld(ClientFixture& f)
{
	HeldCommandPtr command(new HeldCommand(*f.client));
	f.client->QueueCommand(MojRefCountedPtr<EasCommand>(command.get()));
	return command;
}

std::vector<std::string> Ids(const std::string& a, const std::string& b = "", const std::string& c = "")
{
	std::vector<std::string> ids(1, a);
	if (!b.empty()) {
		ids.push_back(b);
	}
	if (!c.empty()) {
		ids.push_back(c);
	}
	return ids;
}

// A client in push mode with its first Ping out.
void StartPush(ClientFixture& f, const std::vector<ServerFolder>& folders = InboxOnly())
{
	f.MakeIdle(folders);
	f.client->StartPing();
	ASSERT_EQ(EasClient::State_Pinging, f.client->GetState());
	ASSERT_EQ(1u, f.client->pings.size());
	ASSERT_TRUE(f.client->pings[0]->Waiting());
}

// The newest Ping is answered "nothing changed" after a whole heartbeat.
void QuietHeartbeat(ClientFixture& f)
{
	ASSERT_FALSE(f.client->pings.empty());
	f.client->HeartbeatPasses();
	f.client->pings.back()->Reply(PingReply(1));
	f.Settle();
}

std::string Waits(const TestEasClient& client)
{
	std::string all;
	for (size_t i = 0; i < client.retries.size(); ++i) {
		char one[16];
		snprintf(one, sizeof(one), "%s%d", i ? "," : "", client.retries[i]);
		all += one;
	}
	return all;
}

bool HasError(const MojObject& account)
{
	bool hasError = false;
	(void) account.get("hasError", hasError);
	return hasError;
}

} // namespace

// ---------------------------------------------------------------------------
// The Ping itself
// ---------------------------------------------------------------------------

TEST(EasClientPingTest, ThePingWatchesTheFoldersThatAreSynced)
{
	ClientFixture f;
	std::vector<ServerFolder> mailbox = MailboxFolders();
	// Not the recipient cache: watched, it ended every Ping at once on
	// Exchange Online, with a Sync that failed (status 4) each time.
	mailbox.push_back(ServerFolder("RI", "RecipientInfo", EasFolderType::RecipientCache));
	f.MakeIdle(mailbox);
	f.client->StartPing();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_TRUE(f.client->PingActive());
	EXPECT_TRUE(f.client->PushWanted());
	ASSERT_EQ(1u, f.client->pings.size());
	ASSERT_EQ(1u, f.client->pings[0]->Sent());

	const WbxmlNode request = f.client->pings[0]->Request();
	EXPECT_EQ("540", request.Text(EasTagCode::Ping_HeartbeatInterval));
	const WbxmlNode* folders = request.Find(EasTagCode::Ping_Folders);
	ASSERT_TRUE(folders != NULL);
	std::string watched;
	for (size_t i = 0; i < folders->children.size(); ++i) {
		watched += folders->children[i].Text(EasTagCode::Ping_Id) + ":" +
				   folders->children[i].Text(EasTagCode::Ping_Class) + " ";
	}
	EXPECT_EQ("5:Email 8:Calendar 9:Contacts 7:Tasks ", watched);

	// Started again while it runs: still one ping.
	f.client->StartPing();
	EXPECT_EQ(1u, f.client->pings.size());
}

// The server holds a Ping for the heartbeat: the transfer has to be allowed
// that long, and a little more. With the 30 seconds of every other command
// each Ping would end as a timeout.
TEST(EasClientPingTest, ThePingsTransferMayTakeAsLongAsTheHeartbeat)
{
	ClientFixture f;
	StartPush(f);
	EXPECT_EQ(540, f.client->pings[0]->GetHeartbeatInterval());
	EXPECT_EQ(570, f.client->pings[0]->GetTransferTimeoutSeconds());
	// Any other command keeps the short one.
	f.client->StopPing();
	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ(30, f.client->syncs[0]->GetTransferTimeoutSeconds());
}

TEST(EasClientPingTest, APingStartsOnlyFromIdle)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	const EasClient::State states[] = { EasClient::State_Syncing, EasClient::State_Error,
										EasClient::State_FolderSyncing, EasClient::State_Shutdown };
	for (size_t i = 0; i < sizeof(states) / sizeof(states[0]); ++i) {
		f.client->SetState(states[i]);
		f.client->StartPing();
		EXPECT_EQ(states[i], f.client->GetState());
		EXPECT_FALSE(f.client->PingActive());
		EXPECT_FALSE(f.client->PushWanted());
	}
	EXPECT_EQ(0u, f.client->pings.size());
}

// Notes are not synced, so not watched; a Ping that names no folder is an
// error to the server. That is no failure of push: there is no Ping.
TEST(EasClientPingTest, WithNothingToWatchThereIsNoPing)
{
	ClientFixture f;
	f.MakeIdle(std::vector<ServerFolder>(1, ServerFolder("10", "Notes", EasFolderType::DefaultNotes)));
	f.client->StartPing();
	f.Settle();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_TRUE(f.client->PushWanted());
	EXPECT_EQ(0u, f.client->pings.size());
	EXPECT_TRUE(f.client->retries.empty());
	EXPECT_EQ(0, f.client->Active());
}

// ---------------------------------------------------------------------------
// What the answers lead to
// ---------------------------------------------------------------------------

// A change on the server is fetched: the folder the Ping names is synced, and
// when that is done the next Ping goes out. (The sync step was commented out:
// the change was noticed, never fetched, and reported again at once.)
TEST(EasClientPingTest, ChangesOnTheServerAreSynced)
{
	ClientFixture f;
	StartPush(f, MailboxFolders());
	f.client->pings[0]->Reply(PingReply(2, Ids("8")));
	EXPECT_EQ(PingCommand::Status_ChangesExist, f.client->pings[0]->GetStatus());
	ASSERT_EQ(1u, f.client->pings[0]->GetChangedFolders().size());
	f.Settle();
	EXPECT_FALSE(f.client->pings[0]->Failed());
	EXPECT_FALSE(f.client->PingActive());
	ASSERT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ("8", f.client->syncs[0]->LastRequest().collectionId);
	EXPECT_EQ("K1", f.client->syncs[0]->LastRequest().syncKey);
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_EQ(1u, f.client->pings.size());

	f.AnswerSyncs();
	EXPECT_EQ("K2", f.client->Folder("8").GetSyncKey());
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	ASSERT_EQ(2u, f.client->pings.size());
	EXPECT_TRUE(f.client->pings[1]->Waiting());
	EXPECT_TRUE(f.client->PingActive());
	EXPECT_TRUE(f.client->retries.empty());
}

// Each changed folder once, however the server lists them, and the next Ping
// only when the last of the Syncs has ended.
TEST(EasClientPingTest, SeveralChangedFoldersAreEachSyncedOnce)
{
	ClientFixture f;
	StartPush(f, MailboxFolders());
	f.client->pings[0]->Reply(PingReply(2, Ids("5", "9", "5")));
	f.Settle();
	ASSERT_EQ(2u, f.client->syncs.size());
	EXPECT_EQ("5", f.client->syncs[0]->LastRequest().collectionId);
	EXPECT_EQ("9", f.client->syncs[1]->LastRequest().collectionId);

	f.client->syncs[0]->Reply(AcceptAll(f.client->syncs[0]->LastRequest(), 0));
	f.Settle();
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_EQ(1u, f.client->pings.size());

	f.AnswerSyncs();
	EXPECT_EQ(2u, f.client->syncs.size());
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_EQ(2u, f.client->pings.size());
}

// The shape of the request, <Folder><Id>, is understood in an answer too.
TEST(EasClientPingTest, AChangedFolderGivenAsAnIdElementIsSyncedToo)
{
	ClientFixture f;
	StartPush(f, MailboxFolders());
	WbxmlEncoder encoder;
	encoder.StartTag(EasTagCode::Ping_Ping);
	encoder.TextInt(EasTagCode::Ping_Status, 2);
	encoder.StartTag(EasTagCode::Ping_Folders);
	encoder.StartTag(EasTagCode::Ping_Folder);
	encoder.Text(EasTagCode::Ping_Id, "7");
	encoder.EndTag(EasTagCode::Ping_Folder);
	encoder.EndTag(EasTagCode::Ping_Folders);
	encoder.EndTag(EasTagCode::Ping_Ping);
	f.client->pings[0]->Reply(encoder.GetWbxml());
	f.Settle();
	ASSERT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ("7", f.client->syncs[0]->LastRequest().collectionId);
}

// A folder the client has never heard of: the folder list is fetched (what
// changed in it, from the key the client has), and then the account is
// synced, the new folder with it.
TEST(EasClientPingTest, AChangeInAnUnknownFolderFetchesTheFolderListFirst)
{
	ClientFixture f;
	StartPush(f);
	f.client->pings[0]->Reply(PingReply(2, Ids("5", "77")));
	f.Settle();
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_EQ(EasClient::State_FolderSyncing, f.client->GetState());
	EXPECT_EQ(0u, f.client->syncs.size());
	ASSERT_EQ(1u, f.client->folderSyncs.size());
	EXPECT_EQ("F1", f.client->folderSyncs[0]->Request().Text(EasTagCode::FolderHierarchy_SyncKey));

	f.AnswerFolderSync(std::vector<ServerFolder>(1, ServerFolder("77", "New", EasFolderType::UserMail)), "F2");
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	ASSERT_EQ(2u, f.client->syncs.size());
	EXPECT_EQ("5", f.client->syncs[0]->LastRequest().collectionId);
	EXPECT_EQ("77", f.client->syncs[1]->LastRequest().collectionId);
	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_EQ(2u, f.client->pings.size());
}

// "Changes" that name no folder: every folder is looked at.
TEST(EasClientPingTest, ChangesWithoutAFolderSyncTheAccount)
{
	ClientFixture f;
	StartPush(f, MailboxFolders());
	f.client->pings[0]->Reply(PingReply(2));
	f.Settle();
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_EQ(4u, f.client->syncs.size());
	f.AnswerSyncs();
	EXPECT_EQ(2u, f.client->pings.size());
}

// A heartbeat without changes is followed by the next Ping, and that by the
// next. (The step was commented out: after the first quiet heartbeat the
// client stayed "pinging" with nothing on the wire, and push was over.)
TEST(EasClientPingTest, AQuietHeartbeatIsFollowedByTheNextPing)
{
	ClientFixture f;
	StartPush(f);
	for (size_t round = 1; round <= 3; ++round) {
		QuietHeartbeat(f);
		EXPECT_FALSE(f.client->pings[round - 1]->Failed());
		EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
		ASSERT_EQ(round + 1, f.client->pings.size());
		EXPECT_TRUE(f.client->pings[round]->Waiting());
		EXPECT_TRUE(f.client->PingActive());
		// One on the wire, the answered ones gone.
		EXPECT_EQ(1, f.client->Active());
		EXPECT_EQ(0, f.client->Pending());
	}
	EXPECT_TRUE(f.client->retries.empty());
}

// An answer with no body is what a heartbeat that ran out can look like.
TEST(EasClientPingTest, AnEmptyAnswerCountsAsAQuietHeartbeat)
{
	ClientFixture f;
	StartPush(f);
	f.client->HeartbeatPasses();
	f.client->pings[0]->ReplyHttp(200);
	f.Settle();
	EXPECT_FALSE(f.client->pings[0]->Failed());
	EXPECT_EQ(2u, f.client->pings.size());
}

// The server asks for the folder list again in answer to a Ping. That Ping
// is answered - it used to stay "active", which kept every later one from
// being sent - and after the list the account is synced and push goes on.
TEST(EasClientPingTest, APingCanAskForAFolderSync)
{
	ClientFixture f;
	StartPush(f);
	f.client->pings[0]->Reply(PingReply(7));
	f.Settle();
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_EQ(EasClient::State_FolderSyncing, f.client->GetState());
	ASSERT_EQ(1u, f.client->folderSyncs.size());
	EXPECT_EQ("0", f.client->folderSyncs[0]->Request().Text(EasTagCode::FolderHierarchy_SyncKey));
	EXPECT_EQ(1, f.client->Active());

	f.AnswerFolderSync(InboxOnly(), "F2");
	EXPECT_EQ(1u, f.client->syncs.size());
	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	ASSERT_EQ(2u, f.client->pings.size());
	EXPECT_TRUE(f.client->pings[1]->Waiting());
}

// The FolderSync a Ping asked for fails: no Ping is "active" with nothing on
// the wire, and the next request takes the FolderSync up again.
TEST(EasClientPingTest, AFailedFolderSyncAfterAPingLeavesNoPingBehind)
{
	ClientFixture f;
	StartPush(f);
	f.client->pings[0]->Reply(PingReply(7));
	f.Settle();
	ASSERT_EQ(1u, f.client->folderSyncs.size());
	f.client->folderSyncs[0]->ReplyHttp(500);
	f.Settle();
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_EQ(EasClient::State_NeedsFolderSync, f.client->GetState());
	EXPECT_EQ(0, f.client->Active());
	EXPECT_EQ(1u, f.client->pings.size());

	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(2u, f.client->folderSyncs.size());
	f.AnswerFolderSync(InboxOnly(), "F2");
	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_EQ(2u, f.client->pings.size());
}

// ---------------------------------------------------------------------------
// Stopping, and making way for other commands
// ---------------------------------------------------------------------------

TEST(EasClientPingTest, StopPingCancelsThePingAndReturnsTheClientToIdle)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	// Not pinging: nothing to stop.
	f.client->StopPing();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());

	f.client->StartPing();
	ASSERT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_FALSE(f.client->pings[0]->IsTransferAborted());
	f.client->StopPing();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_FALSE(f.client->PushWanted());
	// The transfer on the wire is told to stop.
	EXPECT_TRUE(f.client->pings[0]->IsTransferAborted());
	// Until it has, the command is still there.
	EXPECT_EQ(1, f.client->Active());

	f.client->pings[0]->ReplyAborted();
	f.Settle();
	EXPECT_FALSE(f.client->pings[0]->Failed());
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_EQ(0, f.client->Active());
	// And no new one: push was stopped.
	EXPECT_EQ(1u, f.client->pings.size());
	EXPECT_TRUE(f.client->retries.empty());
}

// The server's answer was on its way when the Ping was stopped. It is not
// acted on - no sync, no next Ping - and the command ends all the same.
TEST(EasClientPingTest, AnAnswerThatArrivesAfterStopPingChangesNothing)
{
	ClientFixture f;
	StartPush(f);
	f.client->StopPing();
	f.client->pings[0]->Reply(PingReply(2, Ids("5")));
	f.Settle();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_EQ(0u, f.client->syncs.size());
	EXPECT_EQ(1u, f.client->pings.size());
	EXPECT_EQ(0, f.client->Active());
	EXPECT_EQ(0, f.client->Pending());

	// A sync is possible, and with push stopped no Ping follows it.
	f.client->GetAccount()->SetSyncFrequency(15);
	f.client->SyncAccount();
	f.AnswerSyncs();
	EXPECT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ(1u, f.client->pings.size());
}

// A result that is not the answer to the Ping the client waits for - there
// is none - is not taken for one.
TEST(EasClientPingTest, AResultNobodyWaitsForIsNotActedOn)
{
	ClientFixture f;
	StartPush(f);
	f.client->StopPing();
	f.client->PingChangesDetected(Ids("5"));
	f.client->PingNoChanges();
	f.Settle();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_EQ(0u, f.client->syncs.size());
	EXPECT_EQ(1u, f.client->pings.size());

	// Nor while the client is doing something else.
	f.client->GetAccount()->SetSyncFrequency(15);
	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(EasClient::State_Syncing, f.client->GetState());
	f.client->PingChangesDetected(Ids("5"));
	f.Settle();
	EXPECT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
}

// Any command's transfer can be stopped, not only a Ping's. One that is not
// a Ping fails as cancelled, whether or not the server had answered.
TEST(EasClientPingTest, ACancelledCommandOfAnotherKindFailsAsCancelled)
{
	for (int answered = 0; answered < 2; ++answered) {
		SCOPED_TRACE(answered);
		ClientFixture f;
		f.client->SeedAccount(f.NewAccount());
		f.Settle();
		f.AnswerOptions();
		f.AnswerProvision();
		ASSERT_EQ(1u, f.client->folderSyncs.size());
		MojRefCountedPtr<TestFolderSyncCommand> folderSync = f.client->folderSyncs[0];
		EXPECT_FALSE(folderSync->IsTransferAborted());
		folderSync->Cancel();
		EXPECT_TRUE(folderSync->IsTransferAborted());
		if (answered) {
			folderSync->Reply(FolderSyncReply(1, "F1", InboxOnly()));
		} else {
			folderSync->ReplyAborted();
		}
		f.Settle();
		EXPECT_EQ(1, folderSync->Failures().count);
		EXPECT_EQ("Request cancelled", folderSync->Failures().text);
		EXPECT_EQ(MailError::CONNECTION_FAILED, folderSync->Failures().code);
		EXPECT_TRUE(f.client->Folders().empty());
		EXPECT_EQ(0, f.client->Active());
		EXPECT_EQ(EasClient::State_NeedsFolderSync, f.client->GetState());
	}
}

// StopPing during a sync leaves the sync alone.
TEST(EasClientPingTest, StopPingDoesNotLeaveAnotherState)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->StartPing();
	f.client->SetState(EasClient::State_Syncing);
	f.client->StopPing();
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_FALSE(f.client->PingActive());
	f.client->CancelPingCommand();
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
}

// A Ping is held by the server for minutes. A command that is queued does
// not wait for it: the Ping is cancelled, the command runs at once, and when
// both are done the next Ping goes out.
TEST(EasClientPingTest, ACommandThatIsQueuedCancelsThePing)
{
	ClientFixture f;
	StartPush(f);
	HeldCommandPtr command = QueueHeld(f);
	EXPECT_TRUE(f.client->pings[0]->IsTransferAborted());
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_TRUE(f.client->PushWanted());
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	// It runs next to the Ping that is still coming back.
	EXPECT_TRUE(command->ran);
	EXPECT_EQ(2, f.client->Active());

	f.client->pings[0]->ReplyAborted();
	f.Settle();
	EXPECT_FALSE(f.client->pings[0]->Failed());
	// The command is still running: no Ping next to it.
	EXPECT_EQ(1u, f.client->pings.size());
	EXPECT_EQ(1, f.client->Active());

	command->Complete();
	f.Settle();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	ASSERT_EQ(2u, f.client->pings.size());
	EXPECT_TRUE(f.client->pings[1]->Waiting());
	EXPECT_TRUE(f.client->retries.empty());
}

// The other way round: the command is done before the cancelled Ping has
// come back. The next Ping waits for that.
TEST(EasClientPingTest, TheNextPingWaitsForTheCancelledOneToComeBack)
{
	ClientFixture f;
	StartPush(f);
	HeldCommandPtr command = QueueHeld(f);
	command->Complete();
	f.Settle();
	EXPECT_EQ(1u, f.client->pings.size());
	EXPECT_EQ(1, f.client->Active());

	f.client->pings[0]->ReplyAborted();
	f.Settle();
	EXPECT_EQ(2u, f.client->pings.size());
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_EQ(1, f.client->Active());
}

// An answer that crossed the cancel is not acted on: the command that was
// queued has the client now.
TEST(EasClientPingTest, AnAnswerThatCrossesTheCancelIsNotActedOn)
{
	ClientFixture f;
	StartPush(f);
	HeldCommandPtr command = QueueHeld(f);
	f.client->pings[0]->Reply(PingReply(2, Ids("5")));
	f.Settle();
	EXPECT_EQ(0u, f.client->syncs.size());
	EXPECT_EQ(1, f.client->Active());
	command->Complete();
	f.Settle();
	EXPECT_EQ(2u, f.client->pings.size());
}

// A syncAccount while the client is pinging used to be ignored.
TEST(EasClientPingTest, ASyncAccountDuringAPingSyncsAndPushGoesOn)
{
	ClientFixture f;
	StartPush(f, MailboxFolders());
	f.client->SyncAccount();
	EXPECT_TRUE(f.client->pings[0]->IsTransferAborted());
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	f.Settle();
	EXPECT_EQ(4u, f.client->syncs.size());
	f.client->pings[0]->ReplyAborted();
	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_EQ(2u, f.client->pings.size());
}

TEST(EasClientPingTest, ASyncFolderDuringAPingSyncsAndPushGoesOn)
{
	ClientFixture f;
	StartPush(f, MailboxFolders());
	f.client->SyncFolder(StrObj("9"));
	EXPECT_TRUE(f.client->pings[0]->IsTransferAborted());
	f.Settle();
	ASSERT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ("9", f.client->syncs[0]->LastRequest().collectionId);
	f.client->pings[0]->ReplyAborted();
	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_EQ(2u, f.client->pings.size());
}

// A new token arrives while a Ping is out with the old one. That Ping is
// ended; the seed's sync runs, and push goes on with the new token.
TEST(EasClientPingTest, ATokenRefreshDuringAPingEndsItAndPushGoesOn)
{
	ClientFixture f;
	f.FirstLogin(InboxOnly());
	f.AnswerSyncs();
	ASSERT_EQ(EasClient::State_Pinging, f.client->GetState());
	ASSERT_EQ(1u, f.client->pings.size());

	f.client->SeedAccount(f.NewAccount("token-2"));
	EXPECT_TRUE(f.client->pings[0]->IsTransferAborted());
	EXPECT_FALSE(f.client->PingActive());
	f.Settle();
	f.client->pings[0]->ReplyAborted();
	f.AnswerSyncs();
	EXPECT_EQ("token-2", f.client->GetAccount()->GetAccessToken());
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	ASSERT_EQ(2u, f.client->pings.size());
	EXPECT_TRUE(f.client->pings[1]->Waiting());
}

TEST(EasClientPingTest, AnAccountErrorEndsThePing)
{
	ClientFixture f;
	StartPush(f);
	f.client->SetAccountError(MailError::BAD_USERNAME_OR_PASSWORD, "the password changed");
	EXPECT_TRUE(f.client->pings[0]->IsTransferAborted());
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_EQ(EasClient::State_Error, f.client->GetState());
	f.client->pings[0]->ReplyAborted();
	f.Settle();
	EXPECT_EQ(1u, f.client->pings.size());
	EXPECT_EQ(0, f.client->Active());
}

// A Ping that was cancelled before its turn came sends nothing when it comes.
TEST(EasClientPingTest, APingCancelledBeforeItRanSendsNothing)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	// Ten commands are all the client runs at once.
	f.client->GetAccount()->SetSyncFrequency(15);
	std::vector<HeldCommandPtr> held;
	for (int i = 0; i < 10; ++i) {
		held.push_back(QueueHeld(f));
	}
	f.client->GetAccount()->SetSyncFrequency(EasAccount::SYNC_PUSH);
	f.client->StartPing();
	ASSERT_EQ(1u, f.client->pings.size());
	ASSERT_EQ(1, f.client->Pending());
	f.client->StopPing();

	held[0]->Complete();
	f.Settle();
	EXPECT_EQ(0u, f.client->pings[0]->Sent());
	EXPECT_FALSE(f.client->pings[0]->Failed());
	EXPECT_EQ(0, f.client->Pending());
	EXPECT_EQ(9, f.client->Active());
	for (size_t i = 1; i < held.size(); ++i) {
		held[i]->Complete();
	}
	f.Settle();
}

// ---------------------------------------------------------------------------
// A Ping that fails, and one that comes back at once: never in a loop
// ---------------------------------------------------------------------------

// A failed Ping is not followed by the next one directly, however long the
// main loop runs, but after a wait; and it leaves nothing "active".
TEST(EasClientPingTest, AFailedPingIsFollowedByTheNextOnlyAfterAWait)
{
	ClientFixture f;
	StartPush(f);
	f.client->pings[0]->ReplyHttp(500);
	f.Settle();
	EXPECT_EQ("Ping failed with HTTP 500", f.client->pings[0]->Failures().text);
	EXPECT_EQ(0, f.client->Active());
	EXPECT_EQ(0, f.client->Pending());
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_TRUE(f.client->PushWanted());
	EXPECT_TRUE(f.client->RetryPending());
	EXPECT_EQ("30", Waits(*f.client));
	for (int i = 0; i < 5; ++i) {
		f.Settle();
	}
	EXPECT_EQ(1u, f.client->pings.size());

	f.client->PingRetryDue();
	f.Settle();
	EXPECT_FALSE(f.client->RetryPending());
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	ASSERT_EQ(2u, f.client->pings.size());
	EXPECT_TRUE(f.client->pings[1]->Waiting());
}

// The wait doubles with each failure. After five in a row from a server that
// answers, push is given up and the account says why; syncing goes on, and
// the next sync tries push once more.
TEST(EasClientPingTest, AfterFiveRefusalsPushStopsWithAnAccountError)
{
	ClientFixture f;
	StartPush(f);
	for (size_t n = 0; n < 4; ++n) {
		ASSERT_EQ(n + 1, f.client->pings.size());
		f.client->pings[n]->Reply(PingReply(4));
		f.Settle();
		ASSERT_TRUE(f.client->RetryPending());
		f.client->PingRetryDue();
		f.Settle();
	}
	EXPECT_EQ("30,60,120,240", Waits(*f.client));
	EXPECT_TRUE(f.AccountRows().empty());

	ASSERT_EQ(5u, f.client->pings.size());
	f.client->pings[4]->Reply(PingReply(4));
	f.Settle();
	EXPECT_EQ("Ping request error", f.client->pings[4]->Failures().text);
	EXPECT_FALSE(f.client->PushWanted());
	EXPECT_FALSE(f.client->RetryPending());
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_EQ("30,60,120,240", Waits(*f.client));
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_TRUE(f.client->PushErrorReported());
	EXPECT_TRUE(HasError(f.AccountRow()));
	EXPECT_EQ("Ping request error", StrOf(f.AccountRow(), "errorText"));
	for (int i = 0; i < 5; ++i) {
		f.Settle();
	}
	EXPECT_EQ(5u, f.client->pings.size());

	// The account still syncs, and the sync is followed by one more try.
	f.client->SyncAccount();
	f.AnswerSyncs();
	EXPECT_EQ(1u, f.client->syncs.size());
	ASSERT_EQ(6u, f.client->pings.size());
	// It works again: the error is taken back.
	QuietHeartbeat(f);
	EXPECT_FALSE(f.client->PushErrorReported());
	EXPECT_FALSE(HasError(f.AccountRow()));
	EXPECT_EQ("", StrOf(f.AccountRow(), "errorText"));
	EXPECT_EQ(7u, f.client->pings.size());
	EXPECT_EQ(1u, f.AccountRows().size());
}

// And when that one more try is refused too, it is the only one.
TEST(EasClientPingTest, AfterGivingUpEachSyncTriesPushOnce)
{
	ClientFixture f;
	StartPush(f);
	for (size_t n = 0; n < 5; ++n) {
		ASSERT_EQ(n + 1, f.client->pings.size());
		f.client->pings[n]->ReplyHttp(403);
		f.Settle();
		if (n < 4) {
			f.client->PingRetryDue();
			f.Settle();
		}
	}
	ASSERT_FALSE(f.client->PushWanted());
	f.client->SyncAccount();
	f.AnswerSyncs();
	ASSERT_EQ(6u, f.client->pings.size());
	f.client->pings[5]->ReplyHttp(403);
	f.Settle();
	EXPECT_FALSE(f.client->PushWanted());
	EXPECT_FALSE(f.client->RetryPending());
	EXPECT_EQ(4u, f.client->retries.size());
	EXPECT_EQ(6u, f.client->pings.size());
}

// No connection is the network's doing, not the account's: the Ping is tried
// again for as long as push is wanted, at most every eight minutes, and the
// account gets no error for it.
TEST(EasClientPingTest, ALostConnectionIsRetriedForAsLongAsPushIsWanted)
{
	ClientFixture f;
	StartPush(f);
	for (size_t n = 0; n < 7; ++n) {
		ASSERT_EQ(n + 1, f.client->pings.size());
		f.client->pings[n]->ReplyTransportError();
		f.Settle();
		EXPECT_EQ(MailError::CONNECTION_FAILED, f.client->pings[n]->Failures().code);
		ASSERT_TRUE(f.client->RetryPending());
		f.client->PingRetryDue();
		f.Settle();
	}
	EXPECT_EQ("30,60,120,240,480,480,480", Waits(*f.client));
	EXPECT_TRUE(f.client->PushWanted());
	EXPECT_FALSE(f.client->PushErrorReported());
	EXPECT_TRUE(f.AccountRows().empty());
	EXPECT_EQ(8u, f.client->pings.size());
}

TEST(EasClientPingTest, AnAnsweredPingForgetsTheFailuresBeforeIt)
{
	ClientFixture f;
	StartPush(f);
	f.client->pings[0]->ReplyHttp(500);
	f.Settle();
	f.client->PingRetryDue();
	f.Settle();
	f.client->pings[1]->ReplyHttp(500);
	f.Settle();
	f.client->PingRetryDue();
	f.Settle();
	EXPECT_EQ("30,60", Waits(*f.client));

	QuietHeartbeat(f);
	ASSERT_EQ(4u, f.client->pings.size());
	f.client->pings[3]->ReplyHttp(500);
	f.Settle();
	EXPECT_EQ("30,60,30", Waits(*f.client));
}

// "No changes" is the answer to a heartbeat that ran out. A server, or a
// proxy with an empty 200, that gives it at once would be asked again at
// once for ever: the next Ping waits, longer each time, until one is held.
TEST(EasClientPingTest, AServerThatAnswersAtOnceIsNotAskedInALoop)
{
	ClientFixture f;
	StartPush(f);
	f.client->pings[0]->ReplyHttp(200);
	f.Settle();
	EXPECT_FALSE(f.client->pings[0]->Failed());
	EXPECT_EQ(1u, f.client->pings.size());
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_TRUE(f.client->RetryPending());
	EXPECT_EQ("30", Waits(*f.client));

	for (size_t n = 1; n < 6; ++n) {
		f.client->PingRetryDue();
		f.Settle();
		ASSERT_EQ(n + 1, f.client->pings.size());
		f.client->pings[n]->Reply(PingReply(1));
		f.Settle();
	}
	EXPECT_EQ("30,60,120,240,480,480", Waits(*f.client));
	EXPECT_EQ(6u, f.client->pings.size());
	EXPECT_FALSE(f.client->PushErrorReported());

	// One that is held as it should be, and the Pings follow each other again.
	f.client->PingRetryDue();
	f.Settle();
	QuietHeartbeat(f);
	EXPECT_FALSE(f.client->RetryPending());
	EXPECT_EQ(8u, f.client->pings.size());
	EXPECT_EQ(6u, f.client->retries.size());
}

// Changes can come quickly one after the other, and each is fetched at once.
// But a server that reports a change the Sync does not find would be asked
// as fast as the network goes: from the third time in a row the Ping waits.
TEST(EasClientPingTest, ChangesReportedAtOnceAgainAndAgainSlowThePingDown)
{
	ClientFixture f;
	StartPush(f);
	for (size_t n = 0; n < 2; ++n) {
		ASSERT_EQ(n + 1, f.client->pings.size());
		f.client->pings[n]->Reply(PingReply(2, Ids("5")));
		f.AnswerSyncs();
		EXPECT_TRUE(f.client->retries.empty());
	}
	ASSERT_EQ(3u, f.client->pings.size());
	f.client->pings[2]->Reply(PingReply(2, Ids("5")));
	f.AnswerSyncs();
	// The change is still fetched,
	EXPECT_EQ(3u, f.client->syncs.size());
	// but the next Ping has to wait.
	EXPECT_EQ(3u, f.client->pings.size());
	EXPECT_EQ("30", Waits(*f.client));
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());

	f.client->PingRetryDue();
	f.Settle();
	ASSERT_EQ(4u, f.client->pings.size());
	// A change after a proper wait is nothing unusual.
	f.client->HeartbeatPasses();
	f.client->pings[3]->Reply(PingReply(2, Ids("5")));
	f.AnswerSyncs();
	EXPECT_EQ(5u, f.client->pings.size());
	EXPECT_EQ(1u, f.client->retries.size());
}

// While a Ping waits for its retry, nothing else brings it forward: not a
// command that ends, and not another StartPing().
TEST(EasClientPingTest, AWaitIsNotCutShort)
{
	ClientFixture f;
	StartPush(f);
	f.client->pings[0]->ReplyHttp(500);
	f.Settle();
	ASSERT_TRUE(f.client->RetryPending());

	HeldCommandPtr command = QueueHeld(f);
	command->Complete();
	f.Settle();
	f.client->StartPing();
	f.Settle();
	EXPECT_EQ(1u, f.client->pings.size());
	EXPECT_EQ(1u, f.client->retries.size());
	EXPECT_TRUE(f.client->RetryPending());

	f.client->PingRetryDue();
	f.Settle();
	EXPECT_EQ(2u, f.client->pings.size());
}

// The wait runs out while a sync is running: the Ping follows the sync.
TEST(EasClientPingTest, AWaitThatEndsDuringASyncLeavesThePingToTheSync)
{
	ClientFixture f;
	StartPush(f);
	f.client->pings[0]->ReplyHttp(500);
	f.Settle();
	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(EasClient::State_Syncing, f.client->GetState());
	f.client->PingRetryDue();
	f.Settle();
	EXPECT_EQ(1u, f.client->pings.size());
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());

	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_EQ(2u, f.client->pings.size());
}

TEST(EasClientPingTest, StopPingEndsAWaitToo)
{
	ClientFixture f;
	StartPush(f);
	f.client->pings[0]->ReplyHttp(500);
	f.Settle();
	ASSERT_TRUE(f.client->RetryPending());
	f.client->StopPing();
	EXPECT_FALSE(f.client->RetryPending());
	EXPECT_FALSE(f.client->PushWanted());
	f.client->PingRetryDue();
	f.Settle();
	EXPECT_EQ(1u, f.client->pings.size());
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
}

// The failure of a Ping nobody waits for any more is nobody's failure.
TEST(EasClientPingTest, AFailureAfterStopPingStartsNoWait)
{
	ClientFixture f;
	StartPush(f);
	f.client->StopPing();
	f.client->PingFailed(MailError::INTERNAL_ERROR, "late");
	EXPECT_FALSE(f.client->RetryPending());
	EXPECT_TRUE(f.client->retries.empty());
}

// The client's own timer, with a wait of a second instead of thirty.
TEST(EasClientPingTest, TheClientsTimerSendsTheNextPing)
{
	ClientFixture f;
	f.client->realRetryTimer = true;
	StartPush(f);
	f.client->pings[0]->ReplyHttp(500);
	f.Settle();
	ASSERT_EQ("1", Waits(*f.client));
	ASSERT_EQ(1u, f.client->pings.size());

	const gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
	while (f.client->pings.size() < 2 && g_get_monotonic_time() < deadline) {
		f.Settle();
		usleep(20 * 1000);
	}
	ASSERT_EQ(2u, f.client->pings.size());
	EXPECT_FALSE(f.client->RetryPending());
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
}

// A client that goes away takes its timer with it; so does StopPing().
TEST(EasClientPingTest, ATimerDoesNotOutliveItsClientOrItsPush)
{
	{
		ClientFixture f;
		f.client->realRetryTimer = true;
		StartPush(f);
		f.client->pings[0]->ReplyHttp(500);
		f.Settle();
		ASSERT_TRUE(f.client->RetryPending());
	}
	{
		ClientFixture f;
		f.client->realRetryTimer = true;
		StartPush(f);
		f.client->pings[0]->ReplyHttp(500);
		f.Settle();
		f.client->StopPing();
		const gint64 deadline = g_get_monotonic_time() + 1500 * 1000;
		while (g_get_monotonic_time() < deadline) {
			f.Settle();
			usleep(20 * 1000);
		}
		EXPECT_EQ(1u, f.client->pings.size());
	}
	// Past the time the first client's timer was set for.
	const gint64 deadline = g_get_monotonic_time() + 200 * 1000;
	while (g_get_monotonic_time() < deadline) {
		RunMainLoop();
		usleep(20 * 1000);
	}
	EXPECT_EQ(0, TestEasClient::Live());
}

// ---------------------------------------------------------------------------
// The heartbeat the server wants, and the folders it takes
// ---------------------------------------------------------------------------

// Status 5: the server names the interval it accepts. The Ping is sent again
// with it, and the Pings after it use it too.
TEST(EasClientPingTest, TheServersHeartbeatIsTakenOver)
{
	ClientFixture f;
	StartPush(f);
	MojRefCountedPtr<TestPingCommand> ping = f.client->pings[0];
	ping->Reply(PingReply(5, std::vector<std::string>(), 300));
	f.Settle();
	EXPECT_FALSE(ping->Failed());
	ASSERT_EQ(2u, ping->Sent());
	EXPECT_EQ("300", ping->Request().Text(EasTagCode::Ping_HeartbeatInterval));
	EXPECT_EQ(330, ping->GetTransferTimeoutSeconds());
	EXPECT_EQ(300, f.client->Heartbeat());
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_EQ(1u, f.client->pings.size());

	QuietHeartbeat(f);
	ASSERT_EQ(2u, f.client->pings.size());
	EXPECT_EQ("300", f.client->pings[1]->Request().Text(EasTagCode::Ping_HeartbeatInterval));
}

// A server that refuses the interval it named is not asked a third time.
TEST(EasClientPingTest, AHeartbeatRefusedTwiceFailsThePing)
{
	ClientFixture f;
	StartPush(f);
	MojRefCountedPtr<TestPingCommand> ping = f.client->pings[0];
	ping->Reply(PingReply(5, std::vector<std::string>(), 300));
	f.Settle();
	ASSERT_EQ(2u, ping->Sent());
	ping->Reply(PingReply(5, std::vector<std::string>(), 200));
	f.Settle();
	EXPECT_EQ(2u, ping->Sent());
	EXPECT_EQ("Ping heartbeat interval refused", ping->Failures().text);
	EXPECT_EQ(0, f.client->Active());
	EXPECT_EQ("30", Waits(*f.client));
	// The interval it was sent with last stays.
	EXPECT_EQ(300, f.client->Heartbeat());
}

TEST(EasClientPingTest, AHeartbeatRefusedWithoutAnotherFailsThePing)
{
	ClientFixture f;
	StartPush(f);
	f.client->pings[0]->Reply(PingReply(5));
	f.Settle();
	EXPECT_EQ(1u, f.client->pings[0]->Sent());
	EXPECT_EQ("Ping heartbeat interval refused", f.client->pings[0]->Failures().text);
	EXPECT_EQ(540, f.client->Heartbeat());
	EXPECT_EQ(0, f.client->Active());
}

TEST(EasClientPingTest, AHeartbeatOfZeroOrLessIsNotTakenOver)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->PingHeartbeatChanged(0);
	f.client->PingHeartbeatChanged(-5);
	EXPECT_EQ(540, f.client->Heartbeat());
	f.client->PingHeartbeatChanged(120);
	EXPECT_EQ(120, f.client->Heartbeat());
}

// Status 6: more folders than the server watches. The Ping is sent again
// with as many as it takes; if that is refused as well, it fails.
TEST(EasClientPingTest, TooManyFoldersAreCutToWhatTheServerTakes)
{
	ClientFixture f;
	StartPush(f, MailboxFolders());
	MojRefCountedPtr<TestPingCommand> ping = f.client->pings[0];
	ping->Reply(PingReply(6, std::vector<std::string>(), 0, 2));
	f.Settle();
	ASSERT_EQ(2u, ping->Sent());
	const WbxmlNode request = ping->Request();
	const WbxmlNode* folders = request.Find(EasTagCode::Ping_Folders);
	ASSERT_TRUE(folders != NULL);
	EXPECT_EQ(2u, folders->children.size());

	ping->Reply(PingReply(6, std::vector<std::string>(), 0, 2));
	f.Settle();
	EXPECT_EQ(2u, ping->Sent());
	EXPECT_EQ("Too many folders", ping->Failures().text);
	EXPECT_EQ("30", Waits(*f.client));
}

// An answer the second time round that has no status is not taken for the
// status of the first.
TEST(EasClientPingTest, AnAnswerWithoutAStatusIsAnError)
{
	ClientFixture f;
	StartPush(f);
	MojRefCountedPtr<TestPingCommand> ping = f.client->pings[0];
	ping->Reply(PingReply(5, std::vector<std::string>(), 300));
	f.Settle();
	WbxmlEncoder encoder;
	encoder.StartTag(EasTagCode::Ping_Ping);
	encoder.TextInt(EasTagCode::Ping_HeartbeatInterval, 300);
	encoder.EndTag(EasTagCode::Ping_Ping);
	ping->Reply(encoder.GetWbxml());
	f.Settle();
	EXPECT_EQ("Unknown Ping status", ping->Failures().text);
	EXPECT_EQ(2u, ping->Sent());
}

TEST(EasClientPingTest, EachKindOfRefusalFailsThePing)
{
	struct Case { int http; std::vector<unsigned char> body; MailError::ErrorCode code; const char* text; };
	const Case cases[] = {
		{ 200, PingReply(3), MailError::INTERNAL_ERROR, "Ping request error" },
		{ 200, PingReply(8), MailError::SERVER_ERROR, "Server error" },
		{ 200, PingReply(42), MailError::INTERNAL_ERROR, "Unknown Ping status" },
		{ 200, std::vector<unsigned char>(3, 0xff), MailError::INTERNAL_ERROR, "Failed to parse Ping response" },
		{ 401, std::vector<unsigned char>(), MailError::INTERNAL_ERROR, "Ping failed with HTTP 401" },
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		SCOPED_TRACE(cases[i].text);
		ClientFixture f;
		StartPush(f);
		f.client->pings[0]->Reply(cases[i].http, cases[i].body);
		f.Settle();
		EXPECT_EQ(cases[i].text, f.client->pings[0]->Failures().text);
		EXPECT_EQ(cases[i].code, f.client->pings[0]->Failures().code);
		EXPECT_EQ(1, f.client->pings[0]->Failures().count);
		EXPECT_FALSE(f.client->PingActive());
		EXPECT_EQ(0, f.client->Active());
		EXPECT_EQ("30", Waits(*f.client));
		EXPECT_EQ(1u, f.client->pings.size());
	}
}

// ---------------------------------------------------------------------------
// Real Pings, to a server inside the test: stopping one on the wire
// ---------------------------------------------------------------------------

namespace {

// A push-mode client whose Pings go to the server of the test.
class WireFixture : public ClientFixture
{
public:
	WireFixture()
	{
		MakeIdle(InboxOnly());
		client->GetAccount()->SetServerUrl(server.Url());
		client->realPings = true;
	}

	~WireFixture()
	{
		// The worker threads end before the leak check looks.
		EasNetworkCommand::ShutdownHttpTransfers();
		Settle();
	}

	// Run the main loop and the database until the condition holds; false
	// when it does not within the time.
	template <class CONDITION>
	bool WaitFor(CONDITION condition, int seconds = 8)
	{
		const gint64 deadline = g_get_monotonic_time() + seconds * G_USEC_PER_SEC;
		for (;;) {
			Settle();
			if (condition()) {
				return true;
			}
			if (g_get_monotonic_time() > deadline) {
				return false;
			}
			usleep(5 * 1000);
		}
	}

	bool WaitForRequests(size_t count)
	{
		return WaitFor([&]() { return server.Requests().size() >= count; });
	}

	bool WaitForIdleQueue()
	{
		return WaitFor([&]() { return client->Active() == 0 && client->Pending() == 0; });
	}

	LoopbackServer server;
};

} // namespace

// The Ping is on the wire, held by the server. StopPing() ends the transfer
// there - the server sees the connection close - and the command comes back
// through the main loop and ends, in about a second, not when the heartbeat
// is over.
TEST(EasClientWirePingTest, StopPingEndsTheTransferOnTheWire)
{
	WireFixture f;
	f.server.Hold();
	f.client->StartPing();
	ASSERT_EQ(1u, f.client->sentPings.size());
	ASSERT_TRUE(f.WaitForRequests(1));
	EXPECT_EQ("POST", f.server.Requests()[0].method);
	EXPECT_NE(std::string::npos, f.server.Requests()[0].target.find("Cmd=Ping"));
	EXPECT_EQ(1, f.client->Active());

	const gint64 stopped = g_get_monotonic_time();
	f.client->StopPing();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	ASSERT_TRUE(f.WaitForIdleQueue());
	EXPECT_LT(g_get_monotonic_time() - stopped, 5 * G_USEC_PER_SEC);
	EXPECT_TRUE(f.WaitFor([&]() { return f.server.HungUp() == 1; }));
	EXPECT_FALSE(f.client->sentPings[0]->IsRunning());
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_EQ(1u, f.client->sentPings.size());
	EXPECT_TRUE(f.client->retries.empty());
}

// A command is queued while the Ping is held: the Ping is taken off the
// wire, and when the command is done the next Ping reaches the server.
TEST(EasClientWirePingTest, ACommandEndsTheHeldPingAndTheNextOneGoesOut)
{
	WireFixture f;
	f.server.Hold();
	f.server.Hold();
	f.client->StartPing();
	ASSERT_TRUE(f.WaitForRequests(1));

	HeldCommandPtr command = QueueHeld(f);
	EXPECT_TRUE(command->ran);
	ASSERT_TRUE(f.WaitFor([&]() { return f.client->Active() == 1; }));
	EXPECT_EQ(1u, f.client->sentPings.size());
	EXPECT_TRUE(f.WaitFor([&]() { return f.server.HungUp() == 1; }));

	command->Complete();
	ASSERT_TRUE(f.WaitForRequests(2));
	EXPECT_EQ(2u, f.client->sentPings.size());
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());

	f.client->StopPing();
	ASSERT_TRUE(f.WaitForIdleQueue());
	EXPECT_TRUE(f.WaitFor([&]() { return f.server.HungUp() == 2; }));
}

// Stopped and started again and again, each Ping while the one before is
// still coming back from its worker thread.
TEST(EasClientWirePingTest, PingsStoppedAndStartedInARowAllComeBack)
{
	WireFixture f;
	for (int i = 0; i < 6; ++i) {
		f.server.Hold();
	}
	for (size_t i = 0; i < 6; ++i) {
		f.client->StartPing();
		ASSERT_EQ(i + 1, f.client->sentPings.size());
		if (i % 2 == 0) {
			ASSERT_TRUE(f.WaitForRequests(i / 2 + 1));
		}
		f.client->StopPing();
		if (i % 2 == 0) {
			ASSERT_TRUE(f.WaitForIdleQueue());
		}
	}
	ASSERT_TRUE(f.WaitForIdleQueue());
	for (size_t i = 0; i < f.client->sentPings.size(); ++i) {
		EXPECT_FALSE(f.client->sentPings[i]->IsRunning()) << i;
	}
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
}

// An answer comes back from the worker thread to the main loop and is acted
// on there: the changed folder is synced.
TEST(EasClientWirePingTest, AnAnswerFromTheServerIsActedOnOnTheMainLoop)
{
	WireFixture f;
	const std::vector<unsigned char> body = PingReply(2, Ids("5"));
	f.server.Answer(200, "Content-Type: application/vnd.ms-sync.wbxml\r\n",
					std::string(body.begin(), body.end()));
	f.client->StartPing();
	ASSERT_TRUE(f.WaitFor([&]() { return f.client->syncs.size() == 1; }));
	EXPECT_EQ("5", f.client->syncs[0]->LastRequest().collectionId);
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	ASSERT_EQ(1u, f.server.Requests().size());
	EXPECT_EQ("application/vnd.ms-sync.wbxml", f.server.Requests()[0].Header("content-type"));
	EXPECT_FALSE(f.server.Requests()[0].body.empty());
	f.client->StopPing();
}

// The time a Ping's transfer may take is the command's: here one second, and
// the server holds the Ping for longer.
TEST(EasClientWirePingTest, ATransferThatTakesLongerThanItMayFailsThePing)
{
	WireFixture f;
	f.client->realPingTimeout = 1;
	f.server.Hold();
	f.client->StartPing();
	ASSERT_TRUE(f.WaitForRequests(1));
	ASSERT_TRUE(f.WaitFor([&]() { return f.client->RetryPending(); }, 6));
	EXPECT_EQ("30", Waits(*f.client));
	EXPECT_EQ(0, f.client->Active());
	EXPECT_FALSE(f.client->PingActive());
}

// Nothing listens: the Ping fails as "no connection", and waits.
TEST(EasClientWirePingTest, AServerThatIsNotThereIsAFailedPing)
{
	WireFixture f;
	f.client->GetAccount()->SetServerUrl(LoopbackServer::ClosedUrl());
	f.client->StartPing();
	ASSERT_TRUE(f.WaitFor([&]() { return f.client->RetryPending(); }));
	EXPECT_EQ("30", Waits(*f.client));
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_EQ(0, f.client->Active());
	EXPECT_TRUE(f.server.Requests().empty());
}

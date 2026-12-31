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


// The life of a client, more than once in one process: made, seeded, run up
// to syncing, taken down - in the middle of a command, in the middle of a
// database call, and at rest - and made again. Run under ASan with leak
// detection this shows that a client taken down leaves nothing behind and
// nothing pointing at it; the count of live clients shows it everywhere.
//
// A client goes the way the service lets it go at shutdown (EasBusDispatcher::
// close()): its last reference is dropped, and what was asked of the database
// and the bus and not answered yet is dropped with them, unanswered.

#include <gtest/gtest.h>
#include "client/TestEasClient.h"

namespace {

// Drop the fixture's client and everything it still waits for.
void TakeDown(ClientFixture& f)
{
	f.client.reset();
	f.bus.Drop();
	f.db->DropPending();
	RunMainLoop();
}

} // namespace

TEST(EasClientLifecycleTest, AClientTakenDownAtRestIsGone)
{
	ASSERT_EQ(0, TestEasClient::Live());
	ClientFixture f;
	EXPECT_EQ(1, TestEasClient::Live());
	f.FirstLogin(MailboxFolders());
	f.AnswerSyncs();
	f.client->StopPing();
	f.Settle();
	ASSERT_EQ(EasClient::State_Idle, f.client->GetState());

	TakeDown(f);
	EXPECT_EQ(0, TestEasClient::Live());
}

// Every point of the handshake and of the sync at which a command waits for
// the server.
TEST(EasClientLifecycleTest, AClientTakenDownInTheMiddleOfACommandIsGone)
{
	for (int stop = 0; stop < 6; ++stop) {
		SCOPED_TRACE(stop);
		ClientFixture f;
		f.client->SeedAccount(f.NewAccount());
		f.Settle();
		if (stop >= 1) {
			f.AnswerOptions();
		}
		if (stop >= 2) {
			// Between the two requests of Provision.
			f.client->provisions[0]->Reply(ProvisionReply(1, 1, "temp-key"));
			f.Settle();
		}
		if (stop >= 3) {
			f.client->provisions[0]->Reply(ProvisionReply(1, 1, "final-key"));
			f.Settle();
		}
		if (stop >= 4) {
			f.AnswerFolderSync(MailboxFolders());
			EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
			EXPECT_EQ(4, f.client->Active());
		}
		if (stop >= 5) {
			f.AnswerSyncs();
			EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
		}
		EXPECT_GE(f.client->Active(), 1);

		TakeDown(f);
		EXPECT_EQ(0, TestEasClient::Live());
	}
}

// Taken down while the database still owes answers, to the client itself (the
// account lookup, a save) and to its commands (the Syncs reading their
// folders). Those answers never come.
TEST(EasClientLifecycleTest, AClientTakenDownInTheMiddleOfADatabaseCallIsGone)
{
	{
		ClientFixture f;
		f.client->SeedAccount(f.NewAccount());
		ASSERT_EQ(1u, f.db->Pending());
		TakeDown(f);
		EXPECT_EQ(0, TestEasClient::Live());
	}
	{
		ClientFixture f;
		f.client->SeedAccount(f.NewAccount());
		f.Settle();
		f.AnswerOptions();
		f.AnswerProvision();
		// The folders arrive; the database is not given the time to store them.
		f.client->folderSyncs[0]->Reply(FolderSyncReply(1, "F1", MailboxFolders()));
		ASSERT_GE(f.db->Pending(), 1u);
		TakeDown(f);
		EXPECT_EQ(0, TestEasClient::Live());
	}
	{
		ClientFixture f;
		f.MakeIdle(MailboxFolders());
		f.client->SetAccountError(MailError::INTERNAL_ERROR, "saved on the way out");
		f.client->ClearAccountError();
		f.client->SyncAccount();
		// The save, and the Syncs that read their folder before they ask.
		ASSERT_GE(f.db->Pending(), 2u);
		EXPECT_EQ(4, f.client->Active());
		TakeDown(f);
		EXPECT_EQ(0, TestEasClient::Live());
	}
	{
		// While the Accounts service owes the token.
		ClientFixture f;
		f.client->SeedAccountWithCredentials(f.NewAccount(""));
		ASSERT_EQ(1u, f.bus.Calls().size());
		TakeDown(f);
		EXPECT_EQ(0, TestEasClient::Live());
	}
	{
		// While the purge of a deleted account runs.
		ClientFixture f;
		f.StoreAccount("16.1", "policy-9", "F7");
		f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox);
		f.client->PurgeAccountData();
		ASSERT_TRUE(f.db->Pump());
		ASSERT_EQ(3u, f.db->Pending());
		TakeDown(f);
		EXPECT_EQ(0, TestEasClient::Live());
	}
}

// A second client for the account in the same process picks up what the
// first one stored, and the first one's unfinished business does not reach it.
TEST(EasClientLifecycleTest, AClientMadeAgainCarriesOnFromTheDatabase)
{
	ClientFixture f;
	f.FirstLogin(MailboxFolders());
	ASSERT_EQ(EasClient::State_Syncing, f.client->GetState());
	// The Inbox is answered once; the Syncs are all still out.
	f.client->syncs[0]->Reply(SyncReply().Key("K1"));
	f.Settle();
	const size_t firstsCommands = f.client->CommandsMade();
	ASSERT_GE(f.client->Active(), 3);
	TakeDown(f);
	ASSERT_EQ(0, TestEasClient::Live());

	f.client = f.NewClient();
	EXPECT_EQ(EasClient::State_NeedsAccountInfo, f.client->GetState());
	f.client->SeedAccount(f.NewAccount("token-2"));
	f.Settle();
	// No handshake again, the folders from the database, and a sync.
	EXPECT_EQ(0u, f.client->options.size() + f.client->provisions.size() + f.client->folderSyncs.size());
	EXPECT_EQ(5u, f.client->Folders().size());
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_EQ(4u, f.client->syncs.size());
	EXPECT_LT(f.client->CommandsMade(), firstsCommands);
	EXPECT_EQ(1u, f.AccountRows().size());
	EXPECT_EQ("token-2", StrOf(f.AccountRow(), "accessToken"));
	EXPECT_EQ(5u, f.db->Rows(kFolderKind).size());

	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	TakeDown(f);
	EXPECT_EQ(0, TestEasClient::Live());

	// And a third time, at rest from the start.
	f.client = f.NewClient();
	f.client->SyncAccount();
	f.Settle();
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	f.AnswerSyncs();
	TakeDown(f);
	EXPECT_EQ(0, TestEasClient::Live());
	EXPECT_EQ(0u, f.db->DoubleConnects());
	EXPECT_EQ(0u, f.bus.DoubleConnects());
}

// Two clients of two accounts side by side; one goes, the other carries on.
TEST(EasClientLifecycleTest, TakingOneClientDownLeavesTheOtherRunning)
{
	ClientFixture f;
	MojRefCountedPtr<TestEasClient> other(new TestEasClient(StrObj("account-2"), f.db, f.bus));
	EXPECT_EQ(2, TestEasClient::Live());
	f.FirstLogin(InboxOnly());

	boost::shared_ptr<EasAccount> account = f.NewAccount("token-b");
	account->SetAccountId(StrObj("account-2"));
	other->SeedAccount(account);
	f.Settle();
	ASSERT_EQ(1u, other->options.size());
	ASSERT_TRUE(other->options[0]->Waiting());

	// The first client goes while it syncs. The second one's calls are
	// answered as before, and with the first of them the database lets go of
	// the last request the first client made.
	// (A request that is not answered keeps its caller: the Accounts service
	// and the activity manager have answered the first client's.)
	f.bus.Call("getAccountInfo", 0)->ReplyError(MojErrNotFound, "no such account");
	for (size_t i = 0; i < f.bus.Calls().size(); ++i) {
		const BusCallPtr call = f.bus.Calls()[i];
		if (call->service == "com.palm.activitymanager" && !call->Answered()) {
			call->Reply("{\"returnValue\":true}");
		}
	}
	f.client.reset();
	other->options[0]->ReplyVersions("16.1");
	f.Settle();
	EXPECT_EQ(1, TestEasClient::Live());
	EXPECT_EQ(EasClient::State_Provisioning, other->GetState());
	EXPECT_EQ(2u, f.db->Rows("com.palm.eas.account:1").size());

	other.reset();
	f.bus.Drop();
	f.db->DropPending();
	EXPECT_EQ(0, TestEasClient::Live());
}

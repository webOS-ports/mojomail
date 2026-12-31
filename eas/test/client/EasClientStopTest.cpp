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


// A client taken out of service: Shutdown() for good (its account was
// deleted, the service is closing) and Disable()/Enable() for accountEnabled.
// What it stops, what it answers, what no longer moves it, and that a seed
// without a token cannot put a tokenless account in the place of a good one.

#include <gtest/gtest.h>
#include "client/TestEasClient.h"
#include <string>
#include <vector>

namespace {

// A command that says when it ran, counts how it was failed, and ends when
// the test ends it.
class HeldCommand : public EasCommand
{
public:
	explicit HeldCommand(EasClient& client)
	: EasCommand(client, EasCommandType::Settings), ran(false), failures(0) {}

	virtual void Run() { ran = true; }
	virtual void Failure(MailError::ErrorCode error, const std::string& message)
	{
		++failures;
		failureText = message;
		EasCommand::Failure(error, message);
	}

	bool		ran;
	int			failures;
	std::string	failureText;
};

typedef MojRefCountedPtr<HeldCommand> HeldCommandPtr;

HeldCommandPtr QueueHeld(ClientFixture& f)
{
	HeldCommandPtr command(new HeldCommand(*f.client));
	f.client->QueueCommand(MojRefCountedPtr<EasCommand>(command.get()));
	return command;
}

// More folders than the client runs commands at once.
std::vector<ServerFolder> TwelveMailFolders()
{
	std::vector<ServerFolder> folders;
	for (int i = 0; i < 12; ++i) {
		const std::string id = std::to_string(20 + i);
		folders.push_back(ServerFolder(id, "Folder " + id, EasFolderType::UserMail));
	}
	return folders;
}

// Idle in push mode with the Ping out.
void StartPush(ClientFixture& f)
{
	f.MakeIdle(InboxOnly());
	f.client->StartPing();
	f.Settle();
	ASSERT_TRUE(f.client->PingActive());
	ASSERT_EQ(1u, f.client->pings.size());
}

// Everything that would start something.
void AskForEverything(ClientFixture& f)
{
	f.client->SyncAccount();
	f.client->SyncFolder(f.client->Folders().empty() ? MojObject() : f.client->Folders()[0].GetId(), false);
	f.client->StartPing();
	f.client->CheckQueue();
	f.Settle();
}

} // namespace

// ---------------------------------------------------------------------------
// Shutdown
// ---------------------------------------------------------------------------

TEST(EasClientShutdownTest, WhatWaitsIsFailedAndWhatRunsIsCancelled)
{
	ClientFixture f;
	f.MakeIdle(TwelveMailFolders(), 15);
	f.client->SyncAccount();
	ASSERT_EQ(12u, f.client->syncs.size());
	ASSERT_EQ(10, f.client->Active());
	ASSERT_EQ(2, f.client->Pending());

	f.client->Shutdown();
	EXPECT_TRUE(f.client->IsShutdown());
	EXPECT_EQ(0, f.client->Pending());
	EXPECT_TRUE(f.client->HasActiveCommands());
	size_t failed = 0, cancelled = 0;
	for (size_t i = 0; i < f.client->syncs.size(); ++i) {
		if (f.client->syncs[i]->Failed()) {
			++failed;
			EXPECT_TRUE(f.client->syncs[i]->Requests().empty()) << "a command that ran was failed outright";
			EXPECT_EQ("Request cancelled", f.client->syncs[i]->FailureText());
		} else {
			EXPECT_TRUE(f.client->syncs[i]->IsTransferAborted()) << "sync " << i << " was left running";
			++cancelled;
		}
	}
	EXPECT_EQ(2u, failed);
	EXPECT_EQ(10u, cancelled);

	// The transfers come back stopped. Nothing takes their place.
	for (size_t i = 0; i < f.client->syncs.size(); ++i) {
		if (f.client->syncs[i]->Waiting()) {
			f.client->syncs[i]->ReplyAborted();
		}
	}
	f.Settle();
	EXPECT_FALSE(f.client->HasActiveCommands());
	EXPECT_EQ(12u, f.client->CommandsMade());
	EXPECT_TRUE(f.client->IsShutdown());
}

TEST(EasClientShutdownTest, PushStopsAndItsPingIsCancelled)
{
	ClientFixture f;
	StartPush(f);
	f.client->Shutdown();
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_FALSE(f.client->PushWanted());
	EXPECT_TRUE(f.client->pings[0]->IsTransferAborted());

	f.client->pings[0]->ReplyAborted();
	f.Settle();
	EXPECT_EQ(0, f.client->Active());
	EXPECT_EQ(1u, f.client->pings.size());
	EXPECT_TRUE(f.client->retries.empty());
	EXPECT_TRUE(f.client->IsShutdown());
}

// The wait before the next Ping after a failed one.
TEST(EasClientShutdownTest, AWaitForTheNextPingIsOver)
{
	ClientFixture f;
	StartPush(f);
	f.client->pings[0]->ReplyTransportError();
	f.Settle();
	ASSERT_TRUE(f.client->RetryPending());

	f.client->Shutdown();
	EXPECT_FALSE(f.client->RetryPending());
	f.client->PingRetryDue();
	f.Settle();
	EXPECT_EQ(1u, f.client->pings.size());
}

TEST(EasClientShutdownTest, NothingStartsAfterwards)
{
	ClientFixture f;
	f.MakeIdle(MailboxFolders());
	f.client->Shutdown();
	const size_t dbCalls = f.db->Calls().size();
	// What setting the account asked of the activity manager.
	const size_t busCalls = f.bus.Calls().size();

	AskForEverything(f);
	f.client->SeedAccount(f.NewAccount("token-2"));
	f.client->SeedAccountWithCredentials(f.NewAccount(""));
	f.client->PreferencesChanged();
	f.Settle();
	EXPECT_TRUE(f.client->IsShutdown());
	EXPECT_EQ(0u, f.client->CommandsMade());
	EXPECT_EQ(dbCalls, f.db->Calls().size());
	EXPECT_EQ(busCalls, f.bus.Calls().size());
	EXPECT_EQ("token-1", f.client->GetAccount()->GetAccessToken());
}

// A command handed to a client that is out of service is failed, which is
// how one that answers a bus call tells its caller. It used to be dropped.
TEST(EasClientShutdownTest, ACommandQueuedAfterwardsIsFailedNotDropped)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->Shutdown();
	HeldCommandPtr command = QueueHeld(f);
	f.Settle();
	EXPECT_FALSE(command->ran);
	EXPECT_EQ(1, command->failures);
	EXPECT_EQ("Account is disabled", command->failureText);
	EXPECT_EQ(0, f.client->Pending());
	EXPECT_EQ(0, f.client->Active());
}

// Each step of the handshake is out when the client is shut down, and is
// answered afterwards as if nothing had happened.
TEST(EasClientShutdownTest, AnswersThatComeAfterwardsMoveNothing)
{
	{
		SCOPED_TRACE("Options");
		ClientFixture f;
		f.client->SeedAccount(f.NewAccount());
		f.Settle();
		ASSERT_EQ(1u, f.client->options.size());
		f.client->Shutdown();
		f.client->options[0]->ReplyVersions("14.1,16.1");
		f.Settle();
		EXPECT_TRUE(f.client->IsShutdown());
		EXPECT_EQ(1u, f.client->CommandsMade());
		EXPECT_EQ(0, f.client->Active());
	}
	{
		SCOPED_TRACE("Provision");
		ClientFixture f;
		f.client->SeedAccount(f.NewAccount());
		f.Settle();
		f.AnswerOptions();
		ASSERT_EQ(1u, f.client->provisions.size());
		// Two requests make a Provision; the first is out.
		f.client->Shutdown();
		EXPECT_TRUE(f.client->provisions[0]->IsTransferAborted());
		f.client->provisions[0]->ReplyAborted();
		f.Settle();
		EXPECT_TRUE(f.client->IsShutdown());
		EXPECT_EQ(2u, f.client->CommandsMade());
		EXPECT_EQ(0, f.client->Active());
	}
	{
		SCOPED_TRACE("FolderSync");
		ClientFixture f;
		f.client->SeedAccount(f.NewAccount());
		f.Settle();
		f.AnswerOptions();
		f.AnswerProvision();
		ASSERT_EQ(1u, f.client->folderSyncs.size());
		// The answer is in and the command is storing the folders: no
		// transfer is left to stop, and it finishes what it is doing.
		f.client->folderSyncs[0]->Reply(FolderSyncReply(1, "F1", MailboxFolders()));
		ASSERT_EQ(EasClient::State_FolderSyncing, f.client->GetState());
		f.client->Shutdown();
		const size_t accountWrites = f.db->CallCount("SaveAccount");
		f.Settle();
		EXPECT_EQ(0, f.client->Active());
		EXPECT_TRUE(f.client->IsShutdown());
		EXPECT_EQ(3u, f.client->CommandsMade());
		EXPECT_TRUE(f.client->syncs.empty());
		// The account's record may be gone by now: it is not written again.
		EXPECT_EQ(accountWrites, f.db->CallCount("SaveAccount"));
	}
}

// The account is being read when the client is shut down.
TEST(EasClientShutdownTest, ALookupThatIsOutIsDropped)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F1");
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox);
	f.client->SyncAccount();
	ASSERT_EQ(EasClient::State_GettingAccount, f.client->GetState());

	f.client->Shutdown();
	f.Settle();
	EXPECT_TRUE(f.client->IsShutdown());
	EXPECT_FALSE(f.client->SyncWhenReady());
	EXPECT_EQ(0u, f.client->CommandsMade());
	EXPECT_EQ(0u, f.db->CallCount("GetFolders"));
}

// accountDeleted: the purge is started, then the client is shut down.
TEST(EasClientShutdownTest, APurgeThatIsUnderWayCarriesOn)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F1");
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox);
	f.client->PurgeAccountData();
	f.client->Shutdown();
	f.Settle();
	EXPECT_TRUE(f.AccountRows().empty());
	EXPECT_TRUE(f.db->Rows(kFolderKind).empty());
	EXPECT_EQ(0u, f.db->DoubleConnects());
}

TEST(EasClientShutdownTest, TwiceIsOnce)
{
	ClientFixture f;
	StartPush(f);
	f.client->Shutdown();
	f.client->Shutdown();
	f.client->Disable();
	f.client->Enable();
	EXPECT_TRUE(f.client->IsShutdown());
	f.client->pings[0]->ReplyAborted();
	f.Settle();
	EXPECT_EQ(1u, f.client->CommandsMade());
}

// ---------------------------------------------------------------------------
// Disable, Enable
// ---------------------------------------------------------------------------

TEST(EasClientEnableTest, DisableStopsPushAndRefusesSyncs)
{
	ClientFixture f;
	StartPush(f);
	f.client->Disable();
	EXPECT_EQ(EasClient::State_Disabled, f.client->GetState());
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_FALSE(f.client->PushWanted());
	EXPECT_TRUE(f.client->pings[0]->IsTransferAborted());
	f.client->pings[0]->ReplyAborted();
	f.Settle();

	AskForEverything(f);
	EXPECT_EQ(EasClient::State_Disabled, f.client->GetState());
	EXPECT_EQ(1u, f.client->CommandsMade());
	EXPECT_EQ(0, f.client->Active());
}

TEST(EasClientEnableTest, DisableStopsASyncThatIsRunning)
{
	ClientFixture f;
	f.MakeIdle(MailboxFolders());
	f.client->SyncAccount();
	const size_t syncs = f.client->syncs.size();
	ASSERT_GT(syncs, 1u);

	f.client->Disable();
	// Those on the wire come back stopped. One that was reading the database
	// reads on and sends, and that transfer is stopped as it starts.
	for (int round = 0; round < 3; ++round) {
		for (size_t i = 0; i < syncs; ++i) {
			ASSERT_TRUE(f.client->syncs[i]->IsTransferAborted()) << i;
			if (f.client->syncs[i]->Waiting()) {
				f.client->syncs[i]->ReplyAborted();
			}
		}
		f.Settle();
	}
	// The last sync to end starts push for a client in service. Not here.
	EXPECT_EQ(EasClient::State_Disabled, f.client->GetState());
	EXPECT_EQ(syncs, f.client->CommandsMade());
	EXPECT_EQ(0, f.client->Active());
	EXPECT_FALSE(f.client->PingActive());
}

TEST(EasClientEnableTest, EnableSyncsAndPushStartsAgain)
{
	ClientFixture f;
	StartPush(f);
	f.client->Disable();
	f.client->pings[0]->ReplyAborted();
	f.Settle();

	f.client->Enable();
	f.Settle();
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	ASSERT_EQ(1u, f.client->syncs.size());
	f.AnswerSyncs();
	f.Settle();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	ASSERT_EQ(2u, f.client->pings.size());
	EXPECT_TRUE(f.client->pings[1]->Waiting());
}

// Enabled again before the cancelled Ping has come back: the old one ends
// without a word and does not count as the new push's failure.
TEST(EasClientEnableTest, EnableBeforeTheCancelledPingIsBack)
{
	ClientFixture f;
	StartPush(f);
	f.client->Disable();
	f.client->Enable();
	f.Settle();
	ASSERT_EQ(1u, f.client->syncs.size());
	f.client->pings[0]->ReplyAborted();
	f.Settle();
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	f.AnswerSyncs();
	f.Settle();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_EQ(2u, f.client->pings.size());
	EXPECT_TRUE(f.client->retries.empty());
}

// Disabled half way through the handshake: enabled, it goes on from the step
// the account still needs.
TEST(EasClientEnableTest, EnableGoesOnWithTheHandshakeWhereItWas)
{
	ClientFixture f;
	f.client->SeedAccount(f.NewAccount());
	f.Settle();
	f.AnswerOptions();
	ASSERT_EQ(1u, f.client->provisions.size());
	f.client->Disable();
	f.client->provisions[0]->ReplyAborted();
	f.Settle();
	ASSERT_EQ(EasClient::State_Disabled, f.client->GetState());
	ASSERT_EQ(2u, f.client->CommandsMade());

	f.client->Enable();
	f.Settle();
	// Options was answered before: the version is known. Provision is next.
	EXPECT_EQ(1u, f.client->options.size());
	ASSERT_EQ(2u, f.client->provisions.size());
	f.AnswerProvision();
	f.AnswerFolderSync(InboxOnly());
	f.Settle();
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_EQ(1u, f.client->syncs.size());
}

// Disabled before the client had read anything (the service was started for
// the accountEnabled call).
TEST(EasClientEnableTest, AClientDisabledBeforeItReadItsAccountReadsItWhenEnabled)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F1");
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox);
	f.client->Disable();
	f.client->SyncAccount();
	f.Settle();
	EXPECT_EQ(0u, f.db->CallCount("GetAccount"));

	f.client->Enable();
	f.Settle();
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_EQ(1u, f.client->syncs.size());
}

// The token bridge refreshes the token of a disabled account.
TEST(EasClientEnableTest, ASeedForADisabledAccountIsKeptForEnable)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->SaveAccountToDatabase();
	f.Settle();
	f.client->Disable();
	const size_t dbCalls = f.db->Calls().size();

	f.client->SeedAccount(f.NewAccount("token-2"));
	f.Settle();
	EXPECT_EQ(EasClient::State_Disabled, f.client->GetState());
	EXPECT_EQ(dbCalls, f.db->Calls().size());
	EXPECT_EQ(0u, f.client->CommandsMade());

	f.client->Enable();
	f.Settle();
	EXPECT_EQ("token-2", f.client->GetAccount()->GetAccessToken());
	EXPECT_EQ("token-2", StrOf(f.AccountRow(), "accessToken"));
	EXPECT_NE(EasClient::State_Disabled, f.client->GetState());
	EXPECT_GT(f.client->CommandsMade(), 0u);
}

// Shut down in between: the kept seed is not for anyone.
TEST(EasClientEnableTest, ShutdownForgetsTheSeedThatWasKept)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->Disable();
	f.client->SeedAccount(f.NewAccount("token-2"));
	f.client->Shutdown();
	f.client->Enable();
	f.Settle();
	EXPECT_TRUE(f.client->IsShutdown());
	EXPECT_EQ("token-1", f.client->GetAccount()->GetAccessToken());
	EXPECT_EQ(0u, f.client->CommandsMade());
}

// accountUpdated without a token, then accountEnabled false before the
// Accounts service has answered: the answer is not waited for any more, and
// its absence is not held against the account.
TEST(EasClientEnableTest, ATokenThatIsBeingReadIsNotWaitedForOnceDisabled)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->SaveAccountToDatabase();
	f.Settle();
	f.client->SeedAccountWithCredentials(f.NewAccount(""));
	ASSERT_TRUE(f.client->TokenReadPending());

	f.client->Disable();
	EXPECT_FALSE(f.client->TokenReadPending());
	EXPECT_TRUE(f.bus.Call("readCredentials")->Cancelled());
	f.Settle();
	EXPECT_EQ(EasClient::State_Disabled, f.client->GetState());
	EXPECT_EQ("", StrOf(f.AccountRow(), "errorText"));
	EXPECT_EQ("token-1", StrOf(f.AccountRow(), "accessToken"));
}

TEST(EasClientEnableTest, AnErrorWhileDisabledLeavesItDisabled)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->Disable();
	f.client->SetAccountError(MailError::INTERNAL_ERROR, "something");
	f.Settle();
	EXPECT_EQ(EasClient::State_Disabled, f.client->GetState());
}

// "Enabled" for a client that was never disabled. The Accounts service says
// it for a new account, once for each capability.
TEST(EasClientEnableTest, EnableOfAnIdleClientSyncsOnce)
{
	ClientFixture f;
	f.MakeIdle(MailboxFolders());
	f.client->Enable();
	const size_t syncs = f.client->syncs.size();
	EXPECT_GT(syncs, 1u);
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	f.client->Enable();
	f.client->Enable();
	f.Settle();
	EXPECT_EQ(syncs, f.client->syncs.size());
}

TEST(EasClientEnableTest, EnableLeavesAClientThatIsAtWorkAlone)
{
	{
		SCOPED_TRACE("push is running");
		ClientFixture f;
		StartPush(f);
		f.client->Enable();
		f.Settle();
		EXPECT_TRUE(f.client->PingActive());
		EXPECT_FALSE(f.client->pings[0]->IsTransferAborted());
		EXPECT_EQ(1u, f.client->CommandsMade());
	}
	{
		SCOPED_TRACE("the handshake is running");
		ClientFixture f;
		f.client->SeedAccount(f.NewAccount());
		f.Settle();
		ASSERT_EQ(1u, f.client->options.size());
		f.client->Enable();
		f.Settle();
		EXPECT_EQ(EasClient::State_GettingOptions, f.client->GetState());
		EXPECT_EQ(1u, f.client->CommandsMade());
	}
	{
		// accountCreated came first and is waiting for the token: the seed
		// that follows starts everything. Reading the account now would find
		// none.
		SCOPED_TRACE("the token is being read");
		ClientFixture f;
		f.client->SeedAccountWithCredentials(f.NewAccount(""));
		f.client->Enable();
		f.Settle();
		EXPECT_EQ(0u, f.db->CallCount("GetAccount"));
		EXPECT_EQ(EasClient::State_NeedsAccountInfo, f.client->GetState());
	}
}

// ---------------------------------------------------------------------------
// A seed without a token, and the account in use
// ---------------------------------------------------------------------------

// accountUpdated for an account that is in use, with no token in the call:
// the token is read from the Accounts service. Until it is there the client
// goes on with the account it has. The tokenless one used to take its place
// at once, so an error in between (here a failed request) saved it, without a
// token, over the record that had one - and the account could not log in
// after the next start.
TEST(EasClientCredentialsTest, AnErrorWhileTheTokenIsReadSavesTheAccountThatHasOne)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->SaveAccountToDatabase();
	f.Settle();
	ASSERT_EQ("token-1", StrOf(f.AccountRow(), "accessToken"));

	f.client->SeedAccountWithCredentials(f.NewAccount(""));
	EXPECT_EQ("token-1", f.client->GetAccount()->GetAccessToken());
	f.client->SetAccountError(MailError::CONNECTION_FAILED, "no route");
	f.Settle();
	ASSERT_EQ(1u, f.AccountRows().size());
	EXPECT_EQ("token-1", StrOf(f.AccountRow(), "accessToken"));
	EXPECT_EQ("no route", StrOf(f.AccountRow(), "errorText"));

	// The token arrives: the seed goes ahead with it.
	f.bus.Call("readCredentials")->Reply("{\"credentials\":{\"accessToken\":\"token-9\"}}");
	f.Settle();
	EXPECT_EQ("token-9", f.client->GetAccount()->GetAccessToken());
	EXPECT_EQ("token-9", StrOf(f.AccountRow(), "accessToken"));
}

// The read fails: the account in use is the one in error, with its token.
TEST(EasClientCredentialsTest, AFailedReadKeepsTheTokenTheAccountHad)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->SaveAccountToDatabase();
	f.Settle();

	boost::shared_ptr<EasAccount> tokenless = f.NewAccount("");
	f.client->SeedAccountWithCredentials(tokenless);
	f.bus.Call("readCredentials")->Reply("{\"returnValue\":true,\"credentials\":{}}");
	f.Settle();
	EXPECT_EQ(EasClient::State_Error, f.client->GetState());
	EXPECT_NE(tokenless.get(), f.client->GetAccount().get());
	EXPECT_EQ("token-1", f.client->GetAccount()->GetAccessToken());
	EXPECT_EQ("token-1", StrOf(f.AccountRow(), "accessToken"));
	EXPECT_EQ("No access token in account credentials", StrOf(f.AccountRow(), "errorText"));
}

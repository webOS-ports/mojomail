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


// The account state machine of EasClient: from a new client through OPTIONS,
// Provision and FolderSync to syncing and pinging, what each answer of the
// server moves it to, and where a failure leaves it. The commands are the
// real ones; their requests are answered here (see TestEasClient.h).

#include <gtest/gtest.h>
#include "client/TestEasClient.h"
#include <string>
#include <vector>

namespace {

std::string Text(const WbxmlNode& root, EasTagCode::EasTag tag)
{
	return root.Text(tag);
}

} // namespace

TEST(EasClientStateTest, ANewClientWaitsForItsAccount)
{
	ClientFixture f;

	EXPECT_EQ(EasClient::State_NeedsAccountInfo, f.client->GetState());
	EXPECT_FALSE(f.client->HasAccount());
	EXPECT_FALSE(f.client->IsShutdown());
	EXPECT_EQ("account-1", f.client->GetAccountIdString());
	f.Settle();
	EXPECT_TRUE(f.db->Calls().empty());
	EXPECT_TRUE(f.bus.Calls().empty());
	EXPECT_EQ(0u, f.client->CommandsMade());
}

// The whole way of a new account, with every request the server sees.
TEST(EasClientStateTest, FirstLoginRunsTheHandshakeThenSyncsThenPings)
{
	ClientFixture f;
	f.client->SeedAccount(f.NewAccount());
	EXPECT_EQ(EasClient::State_GettingAccount, f.client->GetState());
	EXPECT_EQ(0u, f.client->CommandsMade());

	// No record yet: OPTIONS first.
	f.Settle();
	EXPECT_EQ(EasClient::State_GettingOptions, f.client->GetState());
	ASSERT_EQ(1u, f.client->options.size());
	EXPECT_TRUE(f.client->options[0]->Waiting());
	EXPECT_EQ(1u, f.client->CommandsMade());

	f.AnswerOptions("2.5,12.0,12.1,14.0,14.1,16.0,16.1");
	EXPECT_EQ("16.1", f.client->GetProtocolVersion());
	EXPECT_EQ(EasClient::State_Provisioning, f.client->GetState());
	ASSERT_EQ(1u, f.client->provisions.size());
	MojRefCountedPtr<TestProvisionCommand> provision = f.client->provisions[0];
	ASSERT_EQ(1u, provision->Sent());
	EXPECT_EQ("MS-EAS-Provisioning-WBXML", Text(provision->Request(), EasTagCode::Provision_PolicyType));
	EXPECT_FALSE(provision->Request().Has(EasTagCode::Provision_PolicyKey));

	// The policy comes with a temporary key, which the client acknowledges.
	provision->Reply(ProvisionReply(1, 1, "temp-key"));
	f.Settle();
	EXPECT_EQ(EasClient::State_Provisioning, f.client->GetState());
	ASSERT_EQ(2u, provision->Sent());
	EXPECT_EQ("temp-key", Text(provision->Request(), EasTagCode::Provision_PolicyKey));
	EXPECT_EQ("", f.client->GetPolicyKey());

	provision->Reply(ProvisionReply(1, 1, "final-key"));
	f.Settle();
	EXPECT_EQ("final-key", f.client->GetPolicyKey());
	EXPECT_EQ(EasClient::State_FolderSyncing, f.client->GetState());
	ASSERT_EQ(1u, f.client->folderSyncs.size());
	EXPECT_EQ("0", Text(f.client->folderSyncs[0]->Request(), EasTagCode::FolderHierarchy_SyncKey));
	EXPECT_EQ(1u, f.db->Rows("com.palm.securitypolicy.eas:1").size());

	// The folders arrive: they are stored, and the sync the seed asked for
	// starts, one Sync for each folder of a class that is synced.
	f.client->folderSyncs[0]->Reply(FolderSyncReply(1, "F1", MailboxFolders()));
	f.Settle();
	EXPECT_EQ(5u, f.db->Rows(kFolderKind).size());
	EXPECT_EQ(5u, f.client->Folders().size());
	EXPECT_EQ("F1", f.client->FolderSyncKey());
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	ASSERT_EQ(4u, f.client->syncs.size());
	EXPECT_FALSE(f.client->SyncWhenReady());

	// One record for the account, with what the handshake found out.
	const MojObject account = f.AccountRow();
	EXPECT_EQ("16.1", StrOf(account, "protocolVersion"));
	EXPECT_EQ("final-key", StrOf(account, "policyKey"));
	EXPECT_EQ("F1", StrOf(account, "folderSyncKey"));
	EXPECT_EQ("token-1", StrOf(account, "accessToken"));
	EXPECT_EQ("https://eas.example.invalid", StrOf(account, "serverUrl"));
	MojObject inboxId;
	ASSERT_TRUE(account.get("inboxFolderId", inboxId));
	EXPECT_EQ(IdStr(f.client->Folder("5").GetId()), IdStr(inboxId));
	EXPECT_EQ("Inbox", f.db->String(inboxId, "displayName"));

	// When the last Sync is done the client starts pushing.
	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_TRUE(f.client->PingActive());
	ASSERT_EQ(1u, f.client->pings.size());
	ASSERT_EQ(1u, f.client->pings[0]->Sent());
	const WbxmlNode ping = f.client->pings[0]->Request();
	EXPECT_EQ("540", Text(ping, EasTagCode::Ping_HeartbeatInterval));
	EXPECT_EQ(4u, ping.Count(EasTagCode::Ping_Folder));
	EXPECT_EQ(0, f.client->Pending());
	EXPECT_EQ(1, f.client->Active());
	EXPECT_EQ(0u, f.db->DoubleConnects());
}

TEST(EasClientStateTest, StateNamesAreTheOnesTheLogsUse)
{
	ClientFixture f;
	EXPECT_STREQ("None", f.client->GetStateName(EasClient::State_None));
	EXPECT_STREQ("NeedsAccountInfo", f.client->GetStateName(EasClient::State_NeedsAccountInfo));
	EXPECT_STREQ("FolderSyncing", f.client->GetStateName(EasClient::State_FolderSyncing));
	EXPECT_STREQ("Idle", f.client->GetStateName(EasClient::State_Idle));
	EXPECT_STREQ("Shutdown", f.client->GetStateName(EasClient::State_Shutdown));

	f.client->SetState(EasClient::State_Shutdown);
	EXPECT_TRUE(f.client->IsShutdown());
	f.client->SetState(EasClient::State_Shutdown);
	EXPECT_EQ(EasClient::State_Shutdown, f.client->GetState());
}

TEST(EasClientStateTest, OptionsPicksTheHighestVersionBothSidesKnow)
{
	ClientFixture f;
	f.client->SeedAccount(f.NewAccount());
	f.Settle();
	f.AnswerOptions("2.5,12.1,14.1,99.0");
	EXPECT_EQ("14.1", f.client->GetProtocolVersion());
	EXPECT_EQ("14.1", StrOf(f.AccountRow(), "protocolVersion"));
}

// Where a stored account is taken up again depends on what it has already.
TEST(EasClientStateTest, AStoredAccountResumesWhereItsHandshakeStopped)
{
	{
		ClientFixture f;
		f.StoreAccount("", "", "");
		f.client->CheckQueue();
		EXPECT_EQ(EasClient::State_GettingAccount, f.client->GetState());
		f.Settle();
		EXPECT_EQ(EasClient::State_GettingOptions, f.client->GetState());
		EXPECT_EQ(1u, f.client->options.size());
		EXPECT_EQ("stored-token", f.client->GetAccount()->GetAccessToken());
	}
	{
		ClientFixture f;
		f.StoreAccount("16.1", "", "");
		f.client->CheckQueue();
		f.Settle();
		EXPECT_EQ(EasClient::State_Provisioning, f.client->GetState());
		EXPECT_EQ(0u, f.client->options.size());
		EXPECT_EQ(1u, f.client->provisions.size());
		EXPECT_EQ("16.1", f.client->GetProtocolVersion());
	}
	{
		ClientFixture f;
		f.StoreAccount("16.1", "policy-9", "");
		f.client->CheckQueue();
		f.Settle();
		EXPECT_EQ(EasClient::State_FolderSyncing, f.client->GetState());
		EXPECT_EQ(0u, f.client->provisions.size());
		EXPECT_EQ(1u, f.client->folderSyncs.size());
		EXPECT_EQ("policy-9", f.client->GetPolicyKey());
	}
	{
		// "0" is the key of a folder list that was never fetched.
		ClientFixture f;
		f.StoreAccount("16.1", "policy-9", "0");
		f.client->CheckQueue();
		f.Settle();
		EXPECT_EQ(EasClient::State_FolderSyncing, f.client->GetState());
		EXPECT_EQ(1u, f.client->folderSyncs.size());
	}
	{
		ClientFixture f;
		f.StoreAccount("16.1", "policy-9", "F7");
		f.client->CheckQueue();
		f.Settle();
		EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
		EXPECT_EQ(0u, f.client->CommandsMade());
		EXPECT_EQ("F7", f.client->FolderSyncKey());
	}
}

// Asking again while the account is on its way does not ask the database twice.
TEST(EasClientStateTest, TheAccountIsFetchedOnce)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7");
	f.client->CheckQueue();
	f.client->CheckQueue();
	f.client->CheckQueue();
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	EXPECT_EQ("account-1", StrOf(f.db->CallArgs("GetAccount"), "accountId"));
	f.Settle();
	f.client->CheckQueue();
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
}

TEST(EasClientStateTest, AKnownPolicyKeySkipsProvision)
{
	ClientFixture f;
	f.StoreAccount("", "policy-9", "");
	f.client->CheckQueue();
	f.Settle();
	f.AnswerOptions();
	EXPECT_EQ(EasClient::State_FolderSyncing, f.client->GetState());
	EXPECT_EQ(0u, f.client->provisions.size());
	EXPECT_EQ(1u, f.client->folderSyncs.size());
}

// A mailbox without a device policy: nothing to acknowledge, key "0".
TEST(EasClientStateTest, NoPolicyOnTheServerProvisionsWithKeyZero)
{
	ClientFixture f;
	f.client->SeedAccount(f.NewAccount());
	f.Settle();
	f.AnswerOptions();
	ASSERT_EQ(1u, f.client->provisions.size());
	f.client->provisions[0]->Reply(ProvisionReply(1, 2, ""));
	f.Settle();
	EXPECT_EQ(1u, f.client->provisions[0]->Sent());
	EXPECT_EQ("0", f.client->GetPolicyKey());
	EXPECT_EQ("0", StrOf(f.AccountRow(), "policyKey"));
	EXPECT_EQ(EasClient::State_FolderSyncing, f.client->GetState());
}

namespace {

// EasClient as the service uses it, with nothing overridden: only to look at
// what its factories make. Nothing is run.
class PlainClient : public EasClient
{
public:
	explicit PlainClient(const boost::shared_ptr<DatabaseInterface>& db)
	: EasClient(NULL, NULL, StrObj("account-1"), db) {}

	std::string Made()
	{
		return CreateOptionsCommand()->Describe() + " " + CreateProvisionCommand()->Describe() + " "
			 + CreateFolderSyncCommand()->Describe() + " "
			 + CreateSyncCommand(StrObj("folder-1"))->Describe() + " " + CreatePingCommand()->Describe();
	}
};

} // namespace

// The seam the tests above stand on: left alone, it makes the real commands.
TEST(EasClientStateTest, TheClientMakesTheRealCommandsUnlessTold)
{
	boost::shared_ptr<FakeEasDatabase> db(new FakeEasDatabase());
	MojRefCountedPtr<PlainClient> client(new PlainClient(db));
	EXPECT_EQ("Options Provision FolderSync Sync Ping", client->Made());
}

TEST(EasClientStateTest, NoAccountIsAnError)
{
	ClientFixture f;
	f.client->SetAccount(boost::shared_ptr<EasAccount>());
	EXPECT_EQ(EasClient::State_Error, f.client->GetState());
	EXPECT_FALSE(f.client->HasAccount());
}

// ---------------------------------------------------------------------------
// A failure at each step
// ---------------------------------------------------------------------------

TEST(EasClientStateTest, WithoutADatabaseTheClientIsInError)
{
	FakeBus bus;
	MojRefCountedPtr<TestEasClient> client(
		new TestEasClient(StrObj("account-1"), boost::shared_ptr<DatabaseInterface>(), bus));
	client->CheckQueue();
	EXPECT_EQ(EasClient::State_Error, client->GetState());
	// Nothing to save to or to purge either.
	client->SaveAccountToDatabase();
	client->PurgeAccountData();
	client->LoadFoldersFromDatabase();
	EXPECT_EQ(EasClient::State_Error, client->GetState());
}

TEST(EasClientStateTest, AnAccountLookupThatCannotBeSentIsAnError)
{
	ClientFixture f;
	f.db->RefuseNext("GetAccount", MojErrInternal);
	f.client->CheckQueue();
	EXPECT_EQ(EasClient::State_Error, f.client->GetState());
	EXPECT_EQ(0u, f.db->Pending());
}

TEST(EasClientStateTest, AFailedAccountLookupIsAnError)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7");
	f.db->FailNext("GetAccount", MojErrDbFatal);
	f.client->CheckQueue();
	f.Settle();
	EXPECT_EQ(EasClient::State_Error, f.client->GetState());
	EXPECT_FALSE(f.client->HasAccount());
	// An error is not left by itself.
	f.client->CheckQueue();
	f.Settle();
	EXPECT_EQ(EasClient::State_Error, f.client->GetState());
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
}

// An account nobody seeded has no server to ask: the handshake stops at
// OPTIONS, with nothing left running.
TEST(EasClientStateTest, AnAccountWithoutARecordStartsBlankAndStopsAtOptions)
{
	ClientFixture f;
	f.client->CheckQueue();
	f.Settle();
	ASSERT_TRUE(f.client->HasAccount());
	EXPECT_EQ("account-1", IdStr(f.client->GetAccount()->GetAccountId()));
	EXPECT_EQ(EasClient::State_NeedsOptions, f.client->GetState());
	ASSERT_EQ(1u, f.client->options.size());
	EXPECT_EQ(0u, f.client->options[0]->Sent());
	EXPECT_EQ(1, f.client->options[0]->Failures().count);
	EXPECT_EQ("No server URL configured", f.client->options[0]->Failures().text);
	EXPECT_EQ(0, f.client->Active());
	EXPECT_EQ(0, f.client->Pending());
}

namespace {

// A fixture seeded and waiting for the answer to OPTIONS.
void SeedToOptions(ClientFixture& f)
{
	f.client->SeedAccount(f.NewAccount());
	f.Settle();
	ASSERT_EQ(1u, f.client->options.size());
	ASSERT_TRUE(f.client->options[0]->Waiting());
}

// What every failed step of the handshake leaves: the client needs that step
// again, with nothing running, nothing queued, no later step begun - and the
// step not sent again by itself, however long the main loop runs.
void ExpectStoppedIn(ClientFixture& f, EasClient::State state)
{
	f.Settle();
	EXPECT_EQ(state, f.client->GetState());
	EXPECT_EQ(0, f.client->Active());
	EXPECT_EQ(0, f.client->Pending());
	EXPECT_EQ(0u, f.client->syncs.size());
	EXPECT_EQ(0u, f.client->pings.size());
	EXPECT_EQ(1u, f.client->options.size());
	EXPECT_LE(f.client->provisions.size(), 1u);
	EXPECT_LE(f.client->folderSyncs.size(), 1u);
}

} // namespace

TEST(EasClientStateTest, RejectedCredentialsStopTheHandshakeAtOptions)
{
	ClientFixture f;
	SeedToOptions(f);
	f.client->options[0]->Reply(401, std::vector<std::string>());
	ExpectStoppedIn(f, EasClient::State_NeedsOptions);
	EXPECT_EQ(MailError::BAD_USERNAME_OR_PASSWORD, f.client->options[0]->Failures().code);
	EXPECT_EQ("", f.client->GetProtocolVersion());
	EXPECT_EQ(0u, f.client->provisions.size());
	// Nothing was learned, so nothing was saved.
	EXPECT_TRUE(f.AccountRows().empty());
}

TEST(EasClientStateTest, AnUnreachableServerStopsTheHandshakeAtOptions)
{
	ClientFixture f;
	SeedToOptions(f);
	f.client->options[0]->ReplyTransportError();
	ExpectStoppedIn(f, EasClient::State_NeedsOptions);
	EXPECT_EQ(1, f.client->options[0]->Failures().count);
	EXPECT_EQ(0u, f.client->provisions.size());
}

TEST(EasClientStateTest, AServerThatNamesNoVersionStopsTheHandshakeAtOptions)
{
	ClientFixture f;
	SeedToOptions(f);
	f.client->options[0]->Reply(200, std::vector<std::string>(1, "Server: something else"));
	ExpectStoppedIn(f, EasClient::State_NeedsOptions);
	EXPECT_EQ("Server did not return protocol versions", f.client->options[0]->Failures().text);
	EXPECT_EQ("", f.client->GetProtocolVersion());

	f.client = f.NewClient();
	SeedToOptions(f);
	f.client->options[0]->Reply(503, std::vector<std::string>());
	ExpectStoppedIn(f, EasClient::State_NeedsOptions);
	EXPECT_EQ("OPTIONS failed with HTTP 503", f.client->options[0]->Failures().text);
}

TEST(EasClientStateTest, AFailedProvisionStopsTheHandshakeThere)
{
	struct Case { int http; std::vector<unsigned char> body; const char* text; };
	const Case cases[] = {
		{ 500, std::vector<unsigned char>(), "Provision failed with HTTP 500" },
		{ 200, std::vector<unsigned char>(), "Empty provision response" },
		{ 200, std::vector<unsigned char>(3, 0xff), "Failed to parse provision response" },
		{ 200, ProvisionReply(2, 1, "temp-key"), "Provisioning failed" },
		{ 200, ProvisionReply(1, 1, ""), "No policy key received" },
		{ 200, RemoteWipeReply(), "Remote wipe requested" },
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		SCOPED_TRACE(cases[i].text);
		ClientFixture f;
		SeedToOptions(f);
		f.AnswerOptions();
		ASSERT_EQ(1u, f.client->provisions.size());
		f.client->provisions[0]->Reply(cases[i].http, cases[i].body);
		ExpectStoppedIn(f, EasClient::State_NeedsProvision);
		EXPECT_EQ(cases[i].text, f.client->provisions[0]->Failures().text);
		EXPECT_EQ("", f.client->GetPolicyKey());
		EXPECT_EQ("", StrOf(f.AccountRow(), "policyKey"));
		EXPECT_EQ(0u, f.client->folderSyncs.size());
	}
}

TEST(EasClientStateTest, AnAcknowledgementWithoutAKeyStopsTheHandshakeAtProvision)
{
	ClientFixture f;
	SeedToOptions(f);
	f.AnswerOptions();
	ASSERT_EQ(1u, f.client->provisions.size());
	f.client->provisions[0]->Reply(ProvisionReply(1, 1, "temp-key"));
	f.Settle();
	// The second answer, to the acknowledgement, carries the key that counts.
	f.client->provisions[0]->ReplyTransportError();
	ExpectStoppedIn(f, EasClient::State_NeedsProvision);
	EXPECT_EQ("", f.client->GetPolicyKey());
	EXPECT_EQ(0u, f.client->folderSyncs.size());
}

TEST(EasClientStateTest, AFailedFolderSyncStopsTheHandshakeThere)
{
	struct Case { int http; std::vector<unsigned char> body; const char* text; };
	const Case cases[] = {
		{ 500, std::vector<unsigned char>(), "HTTP error 500" },
		{ 401, std::vector<unsigned char>(), "Authentication failed" },
		{ 200, std::vector<unsigned char>(), "Empty FolderSync response" },
		{ 200, std::vector<unsigned char>(3, 0xff), "Failed to parse FolderSync response" },
		{ 200, FolderSyncReply(6, "", std::vector<ServerFolder>()), "FolderSync failed" },
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		SCOPED_TRACE(cases[i].text);
		ClientFixture f;
		SeedToOptions(f);
		f.AnswerOptions();
		f.AnswerProvision();
		ASSERT_EQ(1u, f.client->folderSyncs.size());
		f.client->folderSyncs[0]->Reply(cases[i].http, cases[i].body);
		ExpectStoppedIn(f, EasClient::State_NeedsFolderSync);
		EXPECT_EQ(cases[i].text, f.client->folderSyncs[0]->Failures().text);
		EXPECT_TRUE(f.client->Folders().empty());
		EXPECT_TRUE(f.db->Rows(kFolderKind).empty());
		// The sync the seed asked for is still owed.
		EXPECT_TRUE(f.client->SyncWhenReady());
	}
}

// A handshake that stopped is taken up again by the next seed, with the new
// token, from the step that is still missing.
TEST(EasClientStateTest, ASeedRestartsAStoppedHandshake)
{
	ClientFixture f;
	SeedToOptions(f);
	f.AnswerOptions();
	ASSERT_EQ(1u, f.client->provisions.size());
	f.client->provisions[0]->ReplyHttp(500);
	ExpectStoppedIn(f, EasClient::State_NeedsProvision);

	f.client->SeedAccount(f.NewAccount("token-2"));
	f.Settle();
	EXPECT_EQ(EasClient::State_Provisioning, f.client->GetState());
	EXPECT_EQ(1u, f.client->options.size());
	ASSERT_EQ(2u, f.client->provisions.size());
	EXPECT_TRUE(f.client->provisions[1]->Waiting());
	EXPECT_EQ("token-2", f.client->GetAccount()->GetAccessToken());
	f.AnswerProvision();
	f.AnswerFolderSync(InboxOnly());
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_EQ(1u, f.AccountRows().size());
}

// A handshake that stopped is also taken up again by the next request for
// the account, from the step that failed. It used to wait for a seed: the
// state stayed "getting options" (or provisioning, or syncing folders) with
// nothing on the wire, and a syncAccount in that state only waits.
TEST(EasClientStateTest, TheNextSyncAccountRetriesAFailedOptions)
{
	ClientFixture f;
	SeedToOptions(f);
	f.client->options[0]->ReplyTransportError();
	ExpectStoppedIn(f, EasClient::State_NeedsOptions);

	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(2u, f.client->options.size());
	EXPECT_TRUE(f.client->options[1]->Waiting());
	f.AnswerOptions();
	f.AnswerProvision();
	f.AnswerFolderSync(InboxOnly());
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_EQ(1u, f.client->syncs.size());
}

TEST(EasClientStateTest, TheNextSyncAccountRetriesAFailedProvision)
{
	ClientFixture f;
	SeedToOptions(f);
	f.AnswerOptions();
	ASSERT_EQ(1u, f.client->provisions.size());
	f.client->provisions[0]->ReplyHttp(500);
	ExpectStoppedIn(f, EasClient::State_NeedsProvision);

	f.client->SyncAccount();
	f.Settle();
	EXPECT_EQ(1u, f.client->options.size());
	ASSERT_EQ(2u, f.client->provisions.size());
	f.AnswerProvision();
	f.AnswerFolderSync(InboxOnly());
	EXPECT_EQ("policy-9", f.client->GetPolicyKey());
	EXPECT_EQ(1u, f.client->syncs.size());
}

TEST(EasClientStateTest, TheNextSyncFolderRetriesAFailedFolderSync)
{
	ClientFixture f;
	SeedToOptions(f);
	f.AnswerOptions();
	f.AnswerProvision();
	ASSERT_EQ(1u, f.client->folderSyncs.size());
	f.client->folderSyncs[0]->ReplyHttp(500);
	ExpectStoppedIn(f, EasClient::State_NeedsFolderSync);

	f.client->SyncFolder(StrObj("5"));
	f.Settle();
	EXPECT_EQ(1u, f.client->provisions.size());
	ASSERT_EQ(2u, f.client->folderSyncs.size());
	EXPECT_TRUE(f.client->folderSyncs[1]->Waiting());
	f.AnswerFolderSync(InboxOnly());
	// The sync the seed asked for, which takes the folder with it.
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_EQ(1u, f.client->syncs.size());
}

// Any command does: its CheckQueue() is what sends the step again.
TEST(EasClientStateTest, ACommandQueuedAfterAFailedStepRetriesIt)
{
	ClientFixture f;
	SeedToOptions(f);
	f.client->options[0]->Reply(503, std::vector<std::string>());
	ExpectStoppedIn(f, EasClient::State_NeedsOptions);

	f.client->CheckQueue();
	f.Settle();
	EXPECT_EQ(EasClient::State_GettingOptions, f.client->GetState());
	EXPECT_EQ(2u, f.client->options.size());
}

// A step that succeeds completes too; that is not a failure.
TEST(EasClientStateTest, ACompletedStepOfAnotherKindDoesNotStepBack)
{
	ClientFixture f;
	SeedToOptions(f);
	f.AnswerOptions();
	// OPTIONS has completed, with the state at Provisioning.
	EXPECT_EQ(EasClient::State_Provisioning, f.client->GetState());
	EXPECT_EQ(1u, f.client->provisions.size());
	EXPECT_TRUE(f.client->provisions[0]->Waiting());
}

// --- FolderSync status 9: the server refuses the list's sync key ---

// The command asks again from key 0, once, and the list it gets is taken.
TEST(EasClientStateTest, ARefusedFolderSyncKeyIsRetriedFromZero)
{
	ClientFixture f;
	f.client->SetAccount(f.NewAccount());
	f.client->GetAccount()->SetProtocolVersion("16.1");
	f.client->GetAccount()->SetPolicyKey("policy-9");
	f.client->GetAccount()->SetFolderSyncKey("F-stale");
	f.client->SetState(EasClient::State_NeedsFolderSync);
	f.client->CheckQueue();
	f.Settle();
	ASSERT_EQ(1u, f.client->folderSyncs.size());
	MojRefCountedPtr<TestFolderSyncCommand> folderSync = f.client->folderSyncs[0];
	EXPECT_EQ("F-stale", folderSync->Request().Text(EasTagCode::FolderHierarchy_SyncKey));

	folderSync->Reply(FolderSyncReply(9, "", std::vector<ServerFolder>()));
	f.Settle();
	EXPECT_FALSE(folderSync->Failed());
	ASSERT_EQ(2u, folderSync->Sent());
	EXPECT_EQ("0", folderSync->Request().Text(EasTagCode::FolderHierarchy_SyncKey));
	EXPECT_EQ(EasClient::State_FolderSyncing, f.client->GetState());
	EXPECT_EQ(1, f.client->Active());
	// The stale key is forgotten at once, not only when the answer is in.
	EXPECT_EQ("0", f.client->FolderSyncKey());
	EXPECT_EQ("0", f.client->GetAccount()->GetFolderSyncKey());

	folderSync->Reply(FolderSyncReply(1, "F1", InboxOnly()));
	f.Settle();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_EQ("F1", f.client->FolderSyncKey());
	EXPECT_EQ(1u, f.client->Folders().size());
	EXPECT_EQ(0, f.client->Active());
	EXPECT_EQ(1u, f.client->folderSyncs.size());
}

// A server that refuses key 0 too is not asked a third time: the command
// fails and ends, and the client needs the FolderSync again.
TEST(EasClientStateTest, ASecondRefusedFolderSyncKeyFailsTheCommand)
{
	ClientFixture f;
	SeedToOptions(f);
	f.AnswerOptions();
	f.AnswerProvision();
	ASSERT_EQ(1u, f.client->folderSyncs.size());
	MojRefCountedPtr<TestFolderSyncCommand> folderSync = f.client->folderSyncs[0];
	folderSync->Reply(FolderSyncReply(9, "", std::vector<ServerFolder>()));
	f.Settle();
	ASSERT_EQ(2u, folderSync->Sent());
	EXPECT_FALSE(folderSync->Failed());

	folderSync->Reply(FolderSyncReply(9, "", std::vector<ServerFolder>()));
	ExpectStoppedIn(f, EasClient::State_NeedsFolderSync);
	EXPECT_EQ(2u, folderSync->Sent());
	EXPECT_EQ(1, folderSync->Failures().count);
	EXPECT_EQ("FolderSync failed", folderSync->Failures().text);
}

// The folders of the refused answer are not kept for the second one.
TEST(EasClientStateTest, ARefusedFolderSyncAnswerLeavesNoFoldersBehind)
{
	ClientFixture f;
	SeedToOptions(f);
	f.AnswerOptions();
	f.AnswerProvision();
	ASSERT_EQ(1u, f.client->folderSyncs.size());
	std::vector<ServerFolder> stale(1, ServerFolder("99", "Stale", EasFolderType::UserMail));
	f.client->folderSyncs[0]->Reply(FolderSyncReply(9, "", stale));
	f.Settle();
	f.AnswerFolderSync(InboxOnly());
	ASSERT_EQ(1u, f.client->Folders().size());
	EXPECT_EQ("5", f.client->Folders()[0].GetServerId());
	EXPECT_EQ(1u, f.db->Rows(kFolderKind).size());
}

// ---------------------------------------------------------------------------
// The command queue
// ---------------------------------------------------------------------------

namespace {

// A command that says when it ran and ends when the test ends it.
class NoteCommand : public EasCommand
{
public:
	NoteCommand(EasClient& client, std::vector<std::string>& ran, const std::string& name,
				Priority priority = NormalPriority)
	: EasCommand(client, EasCommandType::Settings, priority), m_ran(ran), m_name(name) {}

	virtual void Run() { m_ran.push_back(m_name); }

private:
	std::vector<std::string>&	m_ran;
	std::string					m_name;
};

typedef MojRefCountedPtr<NoteCommand> NoteCommandPtr;

NoteCommandPtr Queue(ClientFixture& f, std::vector<std::string>& ran, const std::string& name,
					 Command::Priority priority = Command::NormalPriority)
{
	NoteCommandPtr command(new NoteCommand(*f.client, ran, name, priority));
	f.client->QueueCommand(MojRefCountedPtr<EasCommand>(command.get()));
	return command;
}

std::string Join(const std::vector<std::string>& names)
{
	std::string all;
	for (size_t i = 0; i < names.size(); ++i) {
		all += (i ? "," : "") + names[i];
	}
	return all;
}

} // namespace

TEST(EasClientQueueTest, AnIdleClientRunsACommandAtOnce)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	std::vector<std::string> ran;
	NoteCommandPtr command = Queue(f, ran, "a");
	EXPECT_EQ("a", Join(ran));
	EXPECT_EQ(1, f.client->Active());
	EXPECT_EQ(0, f.client->Pending());

	command->Complete();
	EXPECT_EQ(0, f.client->Active());
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
}

// The first command for an account nobody loaded sends the client for it,
// and runs when the account is there.
TEST(EasClientQueueTest, ACommandForAColdClientWaitsForTheAccount)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7");
	std::vector<std::string> ran;
	NoteCommandPtr command = Queue(f, ran, "a");
	EXPECT_EQ(EasClient::State_GettingAccount, f.client->GetState());
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	EXPECT_EQ("", Join(ran));
	EXPECT_EQ(1, f.client->Pending());
	EXPECT_EQ("Settings", f.client->NextPending());

	f.Settle();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_EQ("a", Join(ran));
	EXPECT_EQ(0, f.client->Pending());
}

TEST(EasClientQueueTest, AClientThatIsShutDownOrDisabledTakesNoCommands)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	std::vector<std::string> ran;

	f.client->SetState(EasClient::State_Shutdown);
	Queue(f, ran, "a");
	f.client->SetState(EasClient::State_Disabled);
	Queue(f, ran, "b");
	f.client->CheckQueue();
	f.Settle();
	EXPECT_EQ(0, f.client->Pending());
	EXPECT_EQ(0, f.client->Active());
	EXPECT_EQ("", Join(ran));
}

// In error a command is kept, and runs once the error is cleared.
TEST(EasClientQueueTest, CommandsWaitWhileTheAccountIsInError)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->SetAccountError(MailError::CONNECTION_FAILED, "offline");
	f.Settle();
	std::vector<std::string> ran;
	Queue(f, ran, "a");
	f.client->CheckQueue();
	f.Settle();
	EXPECT_EQ("", Join(ran));
	EXPECT_EQ(1, f.client->Pending());

	f.client->ClearAccountError();
	EXPECT_EQ("a", Join(ran));
	EXPECT_EQ(0, f.client->Pending());
}

TEST(EasClientQueueTest, WaitingCommandsRunByPriorityThenInTheOrderTheyCame)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->SetAccountError(MailError::CONNECTION_FAILED, "offline");
	f.Settle();
	std::vector<std::string> ran;
	Queue(f, ran, "low", Command::LowPriority);
	Queue(f, ran, "normal-1");
	Queue(f, ran, "high", Command::HighPriority);
	Queue(f, ran, "normal-2");
	EXPECT_EQ("Settings", f.client->NextPending());
	EXPECT_EQ(4, f.client->Pending());

	f.client->ClearAccountError();
	EXPECT_EQ("high,normal-1,normal-2,low", Join(ran));
}

TEST(EasClientQueueTest, AtMostTenCommandsRunAtOnce)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	std::vector<std::string> ran;
	std::vector<NoteCommandPtr> commands;
	for (int i = 0; i < 12; ++i) {
		commands.push_back(Queue(f, ran, std::string(1, static_cast<char>('a' + i))));
	}
	EXPECT_EQ("a,b,c,d,e,f,g,h,i,j", Join(ran));
	EXPECT_EQ(10, f.client->Active());
	EXPECT_EQ(2, f.client->Pending());

	// A slot that comes free goes to the next in line.
	commands[3]->Complete();
	EXPECT_EQ("a,b,c,d,e,f,g,h,i,j,k", Join(ran));
	EXPECT_EQ(10, f.client->Active());
	EXPECT_EQ(1, f.client->Pending());

	// So does the slot of a command that failed.
	commands[0]->Failure(MailError::INTERNAL_ERROR, "broken");
	EXPECT_EQ("a,b,c,d,e,f,g,h,i,j,k,l", Join(ran));
	EXPECT_EQ(0, f.client->Pending());
	f.Settle();
	EXPECT_EQ(10, f.client->Active());
}

// A command of the handshake occupies the queue's state, not the queue: what
// is queued behind it waits until the client is idle.
TEST(EasClientQueueTest, CommandsQueuedDuringTheHandshakeRunAfterIt)
{
	ClientFixture f;
	f.client->SeedAccount(f.NewAccount());
	f.Settle();
	std::vector<std::string> ran;
	Queue(f, ran, "a");
	EXPECT_EQ(EasClient::State_GettingOptions, f.client->GetState());
	f.AnswerOptions();
	f.AnswerProvision();
	EXPECT_EQ(EasClient::State_FolderSyncing, f.client->GetState());
	f.AnswerFolderSync(InboxOnly());
	EXPECT_EQ("a", Join(ran));
}

// ---------------------------------------------------------------------------
// SyncAccount and SyncFolder
// ---------------------------------------------------------------------------

TEST(EasClientSyncTest, SyncAccountSyncsEveryFolderOfASyncedClass)
{
	ClientFixture f;
	std::vector<ServerFolder> folders = MailboxFolders();
	folders.push_back(ServerFolder("20", "Projects", EasFolderType::UserMail));
	folders.push_back(ServerFolder("21", "Journal", EasFolderType::DefaultJournal));
	folders.push_back(ServerFolder("22", "Odd", EasFolderType::UserCreated));
	f.MakeIdle(folders);

	f.client->SyncAccount();
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	f.Settle();
	// Inbox, Calendar, Contacts, Tasks, Projects: not Notes, Journal or Odd.
	ASSERT_EQ(5u, f.client->syncs.size());
	std::string collections;
	for (size_t i = 0; i < f.client->syncs.size(); ++i) {
		ASSERT_TRUE(f.client->syncs[i]->Waiting()) << i;
		collections += f.client->syncs[i]->LastRequest().collectionId + " ";
	}
	EXPECT_EQ("5 8 9 7 20 ", collections);
	// Each with the key its folder has.
	EXPECT_EQ("K1", f.client->syncs[0]->LastRequest().syncKey);
	EXPECT_EQ("K1", f.client->syncs[4]->LastRequest().syncKey);
	EXPECT_EQ(5, f.client->Active());

	// Asked again while it runs: nothing more.
	f.client->SyncAccount();
	f.Settle();
	EXPECT_EQ(5u, f.client->syncs.size());
}

TEST(EasClientSyncTest, TheAccountsSyncWindowGoesIntoEveryRequest)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(1u, f.client->syncs.size());
	// Three days unless the account says otherwise.
	EXPECT_EQ("2", f.client->syncs[0]->LastRequest().root.Text(EasTagCode::AirSync_FilterType));
	f.AnswerSyncs();
	ASSERT_EQ(EasClient::State_Pinging, f.client->GetState());
	f.client->StopPing();

	f.client->GetAccount()->SetSyncWindow(7);
	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(2u, f.client->syncs.size());
	EXPECT_EQ("3", f.client->syncs[1]->LastRequest().root.Text(EasTagCode::AirSync_FilterType));

	f.AnswerSyncs();
	f.client->StopPing();
	f.client->GetAccount()->SetSyncWindow(30);
	f.client->SyncFolder(StrObj("5"));
	f.Settle();
	ASSERT_EQ(3u, f.client->syncs.size());
	EXPECT_EQ("5", f.client->syncs[2]->LastRequest().root.Text(EasTagCode::AirSync_FilterType));
}

TEST(EasClientSyncTest, WithNoFoldersASyncEndsAtOnceAndThePushStarts)
{
	ClientFixture f;
	f.MakeIdle(std::vector<ServerFolder>());
	f.client->SyncAccount();
	f.Settle();
	EXPECT_EQ(0u, f.client->syncs.size());
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	// With nothing to watch the ping has nothing to send.
	ASSERT_EQ(1u, f.client->pings.size());
	EXPECT_EQ(0u, f.client->pings[0]->Sent());
	EXPECT_EQ("No folders to monitor", f.client->pings[0]->Failures().text);
}

TEST(EasClientSyncTest, WhenTheLastSyncEndsTheClientGoesIdleAndPushes)
{
	ClientFixture f;
	std::vector<ServerFolder> folders = InboxOnly();
	folders.push_back(ServerFolder("20", "Projects", EasFolderType::UserMail));
	f.MakeIdle(folders);
	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(2u, f.client->syncs.size());

	f.client->syncs[0]->Reply(AcceptAll(f.client->syncs[0]->LastRequest(), 0));
	f.Settle();
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_EQ(0u, f.client->pings.size());
	EXPECT_EQ("K2", f.client->Folder("5").GetSyncKey());
	EXPECT_EQ("K1", f.client->Folder("20").GetSyncKey());

	f.client->syncs[1]->Reply(AcceptAll(f.client->syncs[1]->LastRequest(), 0));
	f.Settle();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_EQ(1u, f.client->pings.size());
	EXPECT_EQ("K2", f.client->Folder("20").GetSyncKey());
}

// A failed Sync is over too: the client must not stay in Syncing for it.
TEST(EasClientSyncTest, AFailedSyncEndsTheSyncToo)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly(), 15);
	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(1u, f.client->syncs.size());
	f.client->syncs[0]->ReplyHttp(500);
	f.Settle();
	EXPECT_TRUE(f.client->syncs[0]->Failed());
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_EQ(0, f.client->Active());
	EXPECT_EQ("K1", f.client->Folder("5").GetSyncKey());
}

// An account that syncs on a schedule holds no ping open between syncs.
TEST(EasClientSyncTest, AnAccountOnAScheduleDoesNotPush)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly(), 15);
	f.client->SyncAccount();
	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_EQ(0u, f.client->pings.size());

	// And is ready for the next scheduled sync.
	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(2u, f.client->syncs.size());
	EXPECT_EQ("K2", f.client->syncs[1]->LastRequest().syncKey);
}

TEST(EasClientSyncTest, MoreAvailableQueuesTheNextWindowWithTheNewKey)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly(), 15);
	f.client->GetAccount()->SetSyncWindow(7);
	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(1u, f.client->syncs.size());

	f.client->syncs[0]->Reply(SyncReply().Key("K2").MoreAvailable());
	f.Settle();
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	ASSERT_EQ(2u, f.client->syncs.size());
	ASSERT_TRUE(f.client->syncs[1]->Waiting());
	EXPECT_EQ("K2", f.client->syncs[1]->LastRequest().syncKey);
	EXPECT_EQ("5", f.client->syncs[1]->LastRequest().collectionId);
	EXPECT_EQ("3", f.client->syncs[1]->LastRequest().root.Text(EasTagCode::AirSync_FilterType));

	f.client->syncs[1]->Reply(SyncReply().Key("K3"));
	f.Settle();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_EQ(2u, f.client->syncs.size());
	EXPECT_EQ("K3", f.client->Folder("5").GetSyncKey());
}

TEST(EasClientSyncTest, SyncCompleteForAnUnknownFolderQueuesNothing)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly(), 15);
	const std::vector<MojObject> none;
	const std::vector<std::string> noIds;
	f.client->SyncComplete("77", "K9", none, none, noIds, true);
	f.Settle();
	EXPECT_EQ(0u, f.client->syncs.size());
	EXPECT_EQ("K1", f.client->Folder("5").GetSyncKey());

	// Known, and nothing more to fetch: the key moves, no command.
	f.client->SyncComplete("5", "K9", none, none, noIds, false);
	EXPECT_EQ("K9", f.client->Folder("5").GetSyncKey());
	EXPECT_EQ(0u, f.client->syncs.size());
}

TEST(EasClientSyncTest, AnInvalidSyncKeyIsForgotten)
{
	ClientFixture f;
	std::vector<ServerFolder> folders = InboxOnly();
	folders.push_back(ServerFolder("20", "Projects", EasFolderType::UserMail));
	f.MakeIdle(folders, 15);
	f.client->SyncFolder(StrObj("5"));
	f.Settle();
	ASSERT_EQ(1u, f.client->syncs.size());

	f.client->syncs[0]->Reply(SyncReply().Status(3));
	f.Settle();
	EXPECT_EQ("0", f.client->Folder("5").GetSyncKey());
	EXPECT_EQ("K1", f.client->Folder("20").GetSyncKey());
	EXPECT_EQ("0", f.db->String(f.client->Folder("5").GetId(), "syncKey"));
}

TEST(EasClientSyncTest, SyncFolderTakesTheDatabaseIdOrTheServerId)
{
	ClientFixture f;
	std::vector<ServerFolder> folders = MailboxFolders();
	f.MakeIdle(folders, 15);

	f.client->SyncFolder(f.client->Folder("8").GetId());
	f.Settle();
	ASSERT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ("8", f.client->syncs[0]->LastRequest().collectionId);
	EXPECT_EQ("K1", f.client->syncs[0]->LastRequest().syncKey);
	// A single folder does not make the client "Syncing".
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());

	f.client->SyncFolder(StrObj("5"));
	f.Settle();
	ASSERT_EQ(2u, f.client->syncs.size());
	EXPECT_EQ("5", f.client->syncs[1]->LastRequest().collectionId);

	f.client->SyncFolder(StrObj("no-such-folder"));
	f.client->SyncFolder(MojObject());
	f.Settle();
	EXPECT_EQ(2u, f.client->syncs.size());
}

TEST(EasClientSyncTest, SyncFolderWithResetStartsTheFolderOver)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly(), 15);
	f.client->SyncFolder(StrObj("5"), true);
	EXPECT_EQ("0", f.client->Folder("5").GetSyncKey());
	f.Settle();
	ASSERT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ("0", f.client->syncs[0]->Request(0).syncKey);
}

// --- a syncFolder that comes before the client is ready ---

// After a restart of the service a syncFolder can be the first request for
// its account. It loads the account and the folders and syncs that folder,
// and only that one; it used to find no folders and be dropped.
TEST(EasClientSyncTest, SyncFolderOnAColdClientLoadsTheAccountThenSyncsThatFolder)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	f.StoreFolder("8", "Calendar", EasFolderType::DefaultCalendar, "K6");

	f.client->SyncFolder(StrObj("8"));
	EXPECT_EQ(EasClient::State_GettingAccount, f.client->GetState());
	f.Settle();
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	EXPECT_EQ(1u, f.db->CallCount("GetFolders"));
	ASSERT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ("8", f.client->syncs[0]->LastRequest().collectionId);
	EXPECT_EQ("K6", f.client->syncs[0]->LastRequest().syncKey);
	EXPECT_EQ(2u, f.client->Folders().size());
	// Not a sync of the account.
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
}

// By its db8 _id too, and "reset" is remembered with it.
TEST(EasClientSyncTest, ARememberedSyncFolderKeepsItsResetFlag)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	const MojObject inboxId = f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");

	f.client->SyncFolder(inboxId, true);
	f.Settle();
	ASSERT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ("5", f.client->syncs[0]->Request(0).collectionId);
	EXPECT_EQ("0", f.client->syncs[0]->Request(0).syncKey);
}

// Asked for twice before the client is ready, a folder is synced once; and
// a reset in either request counts.
TEST(EasClientSyncTest, RepeatedSyncFolderOnAColdClientSyncsOnce)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	f.StoreFolder("8", "Calendar", EasFolderType::DefaultCalendar, "K6");

	f.client->SyncFolder(StrObj("5"));
	f.client->SyncFolder(StrObj("5"), true);
	f.client->SyncFolder(StrObj("8"));
	EXPECT_EQ(0u, f.db->DoubleConnects());
	f.Settle();
	ASSERT_EQ(2u, f.client->syncs.size());
	EXPECT_EQ("5", f.client->syncs[0]->Request(0).collectionId);
	EXPECT_EQ("0", f.client->syncs[0]->Request(0).syncKey);
	EXPECT_EQ("8", f.client->syncs[1]->Request(0).collectionId);
	EXPECT_EQ("K6", f.client->syncs[1]->Request(0).syncKey);
}

// With a syncAccount asked for as well the account is synced, once: the
// folder is not synced a second time next to it, but its reset is kept.
TEST(EasClientSyncTest, ARememberedSyncFolderIsPartOfARememberedSyncAccount)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	f.StoreFolder("8", "Calendar", EasFolderType::DefaultCalendar, "K6");

	f.client->SyncFolder(StrObj("8"), true);
	f.client->SyncFolder(StrObj("5"));
	f.client->SyncAccount();
	f.Settle();
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	ASSERT_EQ(2u, f.client->syncs.size());
	EXPECT_EQ("5", f.client->syncs[0]->Request(0).collectionId);
	EXPECT_EQ("K4", f.client->syncs[0]->Request(0).syncKey);
	EXPECT_EQ("8", f.client->syncs[1]->Request(0).collectionId);
	EXPECT_EQ("0", f.client->syncs[1]->Request(0).syncKey);
}

// During the handshake of a first login: run when the folder list is in.
TEST(EasClientSyncTest, SyncFolderDuringTheHandshakeRunsAfterIt)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "0", 15);
	f.client->SyncFolder(StrObj("8"));
	f.Settle();
	ASSERT_EQ(1u, f.client->folderSyncs.size());
	EXPECT_EQ(0u, f.client->syncs.size());
	f.AnswerFolderSync(MailboxFolders());
	ASSERT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ("8", f.client->syncs[0]->LastRequest().collectionId);
}

// A client another request made is idle with no folders read; a syncFolder
// reads them first. One for a folder the account does not have ends there.
TEST(EasClientSyncTest, SyncFolderOnAnIdleClientWithoutFoldersReadsThemFirst)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	f.client->CheckQueue();
	f.Settle();
	ASSERT_EQ(EasClient::State_Idle, f.client->GetState());
	ASSERT_EQ(0u, f.db->CallCount("GetFolders"));

	f.client->SyncFolder(StrObj("5"));
	f.Settle();
	EXPECT_EQ(1u, f.db->CallCount("GetFolders"));
	ASSERT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ("K4", f.client->syncs[0]->LastRequest().syncKey);

	f.client->SyncFolder(StrObj("no-such-folder"));
	f.Settle();
	EXPECT_EQ(1u, f.db->CallCount("GetFolders"));
	EXPECT_EQ(1u, f.client->syncs.size());
}

// The same for a syncAccount: it used to find no folders and end at once.
TEST(EasClientSyncTest, SyncAccountOnAnIdleClientWithoutFoldersReadsThemFirst)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	f.client->CheckQueue();
	f.Settle();
	ASSERT_EQ(EasClient::State_Idle, f.client->GetState());

	f.client->SyncAccount();
	f.Settle();
	EXPECT_EQ(1u, f.db->CallCount("GetFolders"));
	ASSERT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
}

// An account that has no folders is asked for them once, not for ever.
TEST(EasClientSyncTest, AnAccountWithoutFoldersIsAskedForThemOnce)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.client->SyncAccount();
	f.Settle();
	EXPECT_EQ(1u, f.db->CallCount("GetFolders"));
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	f.client->SyncAccount();
	f.client->SyncFolder(StrObj("5"));
	f.Settle();
	EXPECT_EQ(1u, f.db->CallCount("GetFolders"));
	EXPECT_EQ(0u, f.client->syncs.size());
}

// A syncFolder for a client that is in error or shut down is not kept.
TEST(EasClientSyncTest, SyncFolderInErrorOrShutDownIsNotRemembered)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	f.client->SetState(EasClient::State_Shutdown);
	f.client->SyncFolder(StrObj("5"));
	f.client->SetState(EasClient::State_Error);
	f.client->SyncFolder(StrObj("5"));
	f.client->SetState(EasClient::State_NeedsAccountInfo);
	f.client->CheckQueue();
	f.Settle();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_EQ(0u, f.client->syncs.size());
}

TEST(EasClientSyncTest, SyncAccountInErrorOrShutDownDoesNothing)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly(), 15);
	const EasClient::State states[] = { EasClient::State_Error, EasClient::State_Disabled,
										EasClient::State_Shutdown, EasClient::State_None };
	for (size_t i = 0; i < sizeof(states) / sizeof(states[0]); ++i) {
		f.client->SetState(states[i]);
		f.client->SyncAccount();
		f.Settle();
		EXPECT_EQ(states[i], f.client->GetState());
		EXPECT_EQ(0u, f.client->syncs.size());
		EXPECT_FALSE(f.client->SyncWhenReady());
	}
}

// --- a syncAccount that comes before the client is ready ---

// After a restart of the service the first request for an account makes its
// client. When that request is syncAccount, it must load the account and
// sync, not be dropped.
TEST(EasClientSyncTest, SyncAccountOnAColdClientLoadsTheAccountThenSyncs)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	f.StoreFolder("8", "Calendar", EasFolderType::DefaultCalendar, "K6");

	f.client->SyncAccount();
	EXPECT_EQ(EasClient::State_GettingAccount, f.client->GetState());
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	EXPECT_TRUE(f.client->SyncWhenReady());

	f.Settle();
	EXPECT_EQ(1u, f.db->CallCount("GetFolders"));
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_FALSE(f.client->SyncWhenReady());
	ASSERT_EQ(2u, f.client->syncs.size());
	EXPECT_EQ("K4", f.client->syncs[0]->LastRequest().syncKey);
	EXPECT_EQ("K6", f.client->syncs[1]->LastRequest().syncKey);
	EXPECT_EQ(0u, f.client->options.size());

	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
}

// Asked several times before the account is there: one load, one sync.
TEST(EasClientSyncTest, RepeatedSyncAccountOnAColdClientSyncsOnce)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	f.client->SyncAccount();
	f.client->SyncAccount();
	f.client->SyncAccount();
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	f.Settle();
	EXPECT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ(1u, f.db->CallCount("GetFolders"));
	EXPECT_EQ(0u, f.db->DoubleConnects());
}

// The stored account still needs part of the handshake: the sync runs after
// the FolderSync.
TEST(EasClientSyncTest, SyncAccountDuringTheHandshakeRunsAfterIt)
{
	ClientFixture f;
	f.StoreAccount("16.1", "", "", 15);
	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(EasClient::State_Provisioning, f.client->GetState());
	EXPECT_TRUE(f.client->SyncWhenReady());
	// Once more, in the middle of it.
	f.client->SyncAccount();
	EXPECT_EQ(1u, f.client->provisions.size());

	f.AnswerProvision();
	f.AnswerFolderSync(InboxOnly());
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_EQ(1u, f.client->syncs.size());
	EXPECT_FALSE(f.client->SyncWhenReady());
}

// Without the request nothing syncs by itself after a plain load.
TEST(EasClientSyncTest, AClientLoadedForAnotherCommandDoesNotSyncByItself)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	f.client->CheckQueue();
	f.Settle();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_EQ(0u, f.client->syncs.size());
	EXPECT_EQ(0u, f.db->CallCount("GetFolders"));
}

// A warm client that lost its account state only (a re-load) syncs the
// folders it has, without reading them again.
TEST(EasClientSyncTest, ARememberedSyncUsesTheFoldersAlreadyInMemory)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	EasFolder inbox;
	inbox.SetId(f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4"));
	inbox.SetServerId("5");
	inbox.SetType(EasFolderType::DefaultInbox);
	inbox.SetSyncKey("K5");
	f.client->AddFolder(inbox);

	f.client->SyncAccount();
	f.Settle();
	EXPECT_EQ(0u, f.db->CallCount("GetFolders"));
	ASSERT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ("K5", f.client->syncs[0]->LastRequest().syncKey);
}

// ---------------------------------------------------------------------------
// FolderSync results
// ---------------------------------------------------------------------------

TEST(EasClientFolderTest, TheDefaultFoldersBecomeTheAccountsSpecialFolders)
{
	ClientFixture f;
	std::vector<ServerFolder> folders;
	folders.push_back(ServerFolder("5", "Inbox", EasFolderType::DefaultInbox));
	folders.push_back(ServerFolder("6", "Drafts", EasFolderType::DefaultDrafts));
	folders.push_back(ServerFolder("3", "Sent", EasFolderType::DefaultSent));
	folders.push_back(ServerFolder("4", "Deleted", EasFolderType::DefaultDeleted));
	folders.push_back(ServerFolder("2", "Outbox", EasFolderType::DefaultOutbox));
	folders.push_back(ServerFolder("20", "Projects", EasFolderType::UserMail));
	f.FirstLogin(folders);

	const MojObject account = f.AccountRow();
	const char* const props[] = { "inboxFolderId", "draftsFolderId", "sentFolderId",
								  "trashFolderId", "outboxFolderId" };
	const char* const names[] = { "Inbox", "Drafts", "Sent", "Deleted", "Outbox" };
	for (size_t i = 0; i < 5; ++i) {
		MojObject id;
		ASSERT_TRUE(account.get(props[i], id)) << props[i];
		EXPECT_EQ(names[i], f.db->String(id, "displayName")) << props[i];
	}
	EXPECT_EQ(6u, f.client->Folders().size());
}

// Folders the database gave no _id for cannot be pointed at.
TEST(EasClientFolderTest, FoldersWithoutAnIdAreNotMadeSpecialFolders)
{
	ClientFixture f;
	f.MakeIdle(std::vector<ServerFolder>(), 15);
	EasFolder inbox;
	inbox.SetServerId("5");
	inbox.SetDisplayName("Inbox");
	inbox.SetType(EasFolderType::DefaultInbox);
	f.client->FolderSyncSuccess("F2", std::vector<EasFolder>(1, inbox));
	f.Settle();
	EXPECT_TRUE(f.client->GetAccount()->GetInboxFolderId().undefined());
	EXPECT_EQ("F2", f.client->GetAccount()->GetFolderSyncKey());
	EXPECT_EQ("F2", StrOf(f.AccountRow(), "folderSyncKey"));
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_EQ(1u, f.client->Folders().size());
}

// A changed hierarchy: the folder list is fetched again from key 0, and the
// folders reported again replace the ones the client has.
TEST(EasClientFolderTest, FolderSyncRequiredFetchesTheListAgainWithoutDoublingIt)
{
	ClientFixture f;
	f.FirstLogin(InboxOnly());
	f.AnswerSyncs();
	f.client->StopPing();
	ASSERT_EQ(EasClient::State_Idle, f.client->GetState());
	ASSERT_EQ(1u, f.client->Folders().size());
	const std::string inboxId = IdStr(f.client->Folder("5").GetId());

	f.client->FolderSyncRequired();
	EXPECT_EQ("0", f.client->FolderSyncKey());
	EXPECT_EQ("0", f.client->GetAccount()->GetFolderSyncKey());
	EXPECT_EQ(EasClient::State_FolderSyncing, f.client->GetState());
	f.Settle();
	ASSERT_EQ(2u, f.client->folderSyncs.size());
	EXPECT_EQ("0", f.client->folderSyncs[1]->Request().Text(EasTagCode::FolderHierarchy_SyncKey));

	std::vector<ServerFolder> folders = InboxOnly();
	folders.push_back(ServerFolder("20", "Projects", EasFolderType::UserMail));
	f.AnswerFolderSync(folders, "F2");
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_EQ("F2", f.client->FolderSyncKey());
	ASSERT_EQ(2u, f.client->Folders().size());
	EXPECT_EQ(inboxId, IdStr(f.client->Folder("5").GetId()));
	EXPECT_EQ(2u, f.db->Rows(kFolderKind).size());
	EXPECT_EQ(1u, f.AccountRows().size());
}

TEST(EasClientFolderTest, FoldersAreFoundByEitherId)
{
	ClientFixture f;
	f.MakeIdle(MailboxFolders(), 15);
	const MojObject calendarId = f.client->Folder("8").GetId();

	std::string serverId;
	EXPECT_TRUE(f.client->GetFolderServerId(calendarId, serverId));
	EXPECT_EQ("8", serverId);
	serverId.clear();
	EXPECT_TRUE(f.client->GetFolderServerId(StrObj("9"), serverId));
	EXPECT_EQ("9", serverId);
	EXPECT_FALSE(f.client->GetFolderServerId(StrObj("nope"), serverId));
	EXPECT_EQ("9", serverId);

	MojObject id;
	EXPECT_TRUE(f.client->GetFolderIdByServerId("8", id));
	EXPECT_EQ(IdStr(calendarId), IdStr(id));
	EXPECT_FALSE(f.client->GetFolderIdByServerId("nope", id));

	EXPECT_EQ("K1", f.client->GetFolderSyncKeyByServerId("8"));
	EXPECT_EQ("", f.client->GetFolderSyncKeyByServerId("nope"));
	f.client->UpdateFolderSyncKey("8", "K77");
	f.client->UpdateFolderSyncKey("nope", "K78");
	EXPECT_EQ("K77", f.client->GetFolderSyncKeyByServerId("8"));
	EXPECT_EQ("K1", f.client->GetFolderSyncKeyByServerId("5"));

	EXPECT_FALSE(f.client->HasCachedCalendarId());
	f.client->SetCachedCalendarId(StrObj("cal-1"));
	EXPECT_TRUE(f.client->HasCachedCalendarId());
	EXPECT_EQ("cal-1", IdStr(f.client->CachedCalendarId()));
}

// ---------------------------------------------------------------------------
// Ping
// ---------------------------------------------------------------------------

TEST(EasClientPingTest, ThePingWatchesTheFoldersThatAreSynced)
{
	ClientFixture f;
	f.MakeIdle(MailboxFolders());
	f.client->StartPing();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_TRUE(f.client->PingActive());
	ASSERT_EQ(1u, f.client->pings.size());
	ASSERT_EQ(1u, f.client->pings[0]->Sent());

	const WbxmlNode request = f.client->pings[0]->Request();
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
	}
	EXPECT_EQ(0u, f.client->pings.size());
}

TEST(EasClientPingTest, StopPingReturnsTheClientToIdle)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	// Not pinging: nothing to stop.
	f.client->StopPing();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());

	f.client->StartPing();
	ASSERT_EQ(EasClient::State_Pinging, f.client->GetState());
	f.client->StopPing();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_FALSE(f.client->PingActive());

	// The ping on the wire is answered later: that changes nothing.
	f.client->pings[0]->ReplyHttp(200);
	f.Settle();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_EQ(1u, f.client->pings.size());
	EXPECT_EQ(0, f.client->Active());

	// And a sync is possible again, which it is not while pinging.
	f.client->SyncAccount();
	f.Settle();
	EXPECT_EQ(1u, f.client->syncs.size());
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

TEST(EasClientPingTest, ChangesOnTheServerEndThePing)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->StartPing();
	ASSERT_EQ(1u, f.client->pings.size());
	f.client->pings[0]->Reply(PingReply(2, std::vector<std::string>(1, "5")));
	EXPECT_EQ(1u, f.client->pings[0]->GetChangedFolders().size());
	f.Settle();
	EXPECT_FALSE(f.client->pings[0]->Failed());
	// The first ping is done with and no longer counts as running.
	EXPECT_EQ(PingCommand::Status_ChangesExist, f.client->pings[0]->GetStatus());
	EXPECT_EQ(0, f.client->Pending());
}

// OPEN BUG: PingChangesDetected() has its "sync the changed folders" step
// commented out. The client goes to Syncing with nothing queued, falls back
// to Idle when the ping completes and pings again, so in push mode a change
// on the server is noticed and never fetched (and the server answers the
// next ping at once, with the same change). Enable when it is fixed.
TEST(EasClientPingTest, DISABLED_ChangesOnTheServerAreSynced)
{
	ClientFixture f;
	f.MakeIdle(MailboxFolders());
	f.client->StartPing();
	ASSERT_EQ(1u, f.client->pings.size());
	f.client->pings[0]->Reply(PingReply(2, std::vector<std::string>(1, "8")));
	f.Settle();
	ASSERT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ("8", f.client->syncs[0]->LastRequest().collectionId);
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_EQ(2u, f.client->pings.size());
}

// OPEN BUG: PingNoChanges() has its "ping again" step commented out. After
// the first heartbeat without changes the client stays in Pinging, with
// m_pingActive set and no ping on the wire, and StartPing() refuses because
// one is "already active": push ends silently after one heartbeat. Enable
// when it is fixed.
TEST(EasClientPingTest, DISABLED_AQuietHeartbeatIsFollowedByTheNextPing)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->StartPing();
	ASSERT_EQ(1u, f.client->pings.size());
	f.client->pings[0]->Reply(PingReply(1));
	f.Settle();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	ASSERT_EQ(2u, f.client->pings.size());
	EXPECT_TRUE(f.client->pings[1]->Waiting());
}

// What a quiet heartbeat does today, as far as it is right: the answered
// ping is finished and frees its slot.
TEST(EasClientPingTest, AQuietHeartbeatFinishesThePing)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->StartPing();
	ASSERT_EQ(1u, f.client->pings.size());
	f.client->pings[0]->Reply(PingReply(1));
	f.Settle();
	EXPECT_FALSE(f.client->pings[0]->Failed());
	EXPECT_EQ(0, f.client->Active());
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
}

// The server asks for the folder list again in answer to a ping.
TEST(EasClientPingTest, APingCanAskForAFolderSync)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->StartPing();
	ASSERT_EQ(1u, f.client->pings.size());
	f.client->pings[0]->Reply(PingReply(7));
	f.Settle();
	EXPECT_EQ(EasClient::State_FolderSyncing, f.client->GetState());
	ASSERT_EQ(1u, f.client->folderSyncs.size());
	EXPECT_EQ("0", f.client->folderSyncs[0]->Request().Text(EasTagCode::FolderHierarchy_SyncKey));
}

TEST(EasClientPingTest, AFailedPingFreesItsSlot)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->StartPing();
	ASSERT_EQ(1u, f.client->pings.size());
	f.client->pings[0]->ReplyHttp(500);
	f.Settle();
	EXPECT_EQ("Ping failed with HTTP 500", f.client->pings[0]->Failures().text);
	EXPECT_EQ(0, f.client->Active());
	EXPECT_EQ(0, f.client->Pending());
}

// ---------------------------------------------------------------------------
// Account errors
// ---------------------------------------------------------------------------

TEST(EasClientErrorTest, AnAccountErrorIsStoredAndStopsTheClient)
{
	ClientFixture f;
	f.FirstLogin(InboxOnly());
	f.AnswerSyncs();
	f.client->StopPing();

	f.client->SetAccountError(MailError::BAD_USERNAME_OR_PASSWORD, "the password changed");
	EXPECT_EQ(EasClient::State_Error, f.client->GetState());
	EXPECT_TRUE(f.client->GetAccount()->HasError());
	f.Settle();
	MojObject account = f.AccountRow();
	bool hasError = false;
	EXPECT_TRUE(account.get("hasError", hasError));
	EXPECT_TRUE(hasError);
	EXPECT_EQ("the password changed", StrOf(account, "errorText"));

	f.client->SyncAccount();
	f.Settle();
	EXPECT_EQ(1u, f.client->syncs.size());

	f.client->ClearAccountError();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	f.Settle();
	account = f.AccountRow();
	hasError = true;
	EXPECT_TRUE(account.get("hasError", hasError));
	EXPECT_FALSE(hasError);
	EXPECT_EQ("", StrOf(account, "errorText"));
	// The token is still there: the record was updated, not replaced.
	EXPECT_EQ("token-1", StrOf(account, "accessToken"));

	f.client->SyncAccount();
	f.Settle();
	EXPECT_EQ(2u, f.client->syncs.size());
}

TEST(EasClientErrorTest, ClearingAnErrorThatIsNotThereLeavesTheStateAlone)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly());
	f.client->StartPing();
	f.client->ClearAccountError();
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
}

TEST(EasClientErrorTest, AnErrorBeforeTheAccountIsKnownOnlyChangesTheState)
{
	ClientFixture f;
	f.client->SetAccountError(MailError::INTERNAL_ERROR, "early");
	EXPECT_EQ(EasClient::State_Error, f.client->GetState());
	f.Settle();
	EXPECT_TRUE(f.db->Calls().empty());
	f.client->ClearAccountError();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_TRUE(f.db->Calls().empty());
}

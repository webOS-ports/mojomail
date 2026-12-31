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


// How EasClient gets, merges and stores its account: the seed of a new or a
// known account, the credentials and capabilities it asks the Accounts
// service for, the single account record it keeps, and the purge when the
// account is deleted.

#include <gtest/gtest.h>
#include "client/TestEasClient.h"
#include <string>
#include <vector>

namespace {

const char* const kAccountKind = "com.palm.eas.account:1";
const char* const kEmailKindId = "com.palm.email.eas:1";

MojObject PutEmail(ClientFixture& f, const MojObject& folderId, const char* subject)
{
	MojObject row;
	(void) row.putString("_kind", kEmailKindId);
	(void) row.put("folderId", folderId);
	(void) row.putString("subject", subject);
	return f.db->Put(row);
}

// The ids modifyAccount was asked to set, in order.
std::string ProviderIds(const MojObject& payload)
{
	std::string ids;
	MojObject object, providers;
	if (payload.get("object", object) && object.get("capabilityProviders", providers)) {
		for (MojObject::ConstArrayIterator it = providers.arrayBegin(); it != providers.arrayEnd(); ++it) {
			ids += StrOf(*it, "id") + " ";
		}
	}
	return ids;
}

} // namespace

// ---------------------------------------------------------------------------
// SeedAccount
// ---------------------------------------------------------------------------

TEST(EasClientSeedTest, ANewAccountIsTakenAsGivenAndOwesASync)
{
	ClientFixture f;
	boost::shared_ptr<EasAccount> account(new EasAccount());
	account->SetServerUrl("https://eas.example.invalid");
	account->SetAccessToken("token-1");
	f.client->SeedAccount(account);
	EXPECT_EQ(EasClient::State_GettingAccount, f.client->GetState());
	EXPECT_FALSE(f.client->HasAccount());
	f.Settle();

	ASSERT_TRUE(f.client->HasAccount());
	EXPECT_EQ(account.get(), f.client->GetAccount().get());
	// The account belongs to this client whatever the seed said.
	EXPECT_EQ("account-1", IdStr(f.client->GetAccount()->GetAccountId()));
	EXPECT_TRUE(f.client->SyncWhenReady());
	EXPECT_EQ(EasClient::State_GettingOptions, f.client->GetState());
	// Nothing is stored before the server said something worth storing.
	EXPECT_TRUE(f.AccountRows().empty());
}

// accountUpdated with a new token, on a client that just started: the record
// is updated in place, the handshake is not run again, the folders are read
// from the database and synced.
TEST(EasClientSeedTest, ATokenRefreshOnAColdClientUpdatesTheRecordAndSyncs)
{
	ClientFixture f;
	const MojObject recordId = f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	f.StoreFolder("8", "Calendar", EasFolderType::DefaultCalendar, "K6");
	const MojInt64 revBefore = f.db->Int(recordId, "_rev");

	boost::shared_ptr<EasAccount> seed(new EasAccount());
	seed->SetAccountId(f.accountId);
	seed->SetAccessToken("token-2");
	f.client->SeedAccount(seed);
	f.Settle();

	EXPECT_EQ(0u, f.client->options.size() + f.client->provisions.size() + f.client->folderSyncs.size());
	const MojObject account = f.AccountRow();
	MojObject id;
	ASSERT_TRUE(account.get("_id", id));
	EXPECT_EQ(IdStr(recordId), IdStr(id));
	EXPECT_GT(f.db->Int(recordId, "_rev"), revBefore);
	EXPECT_EQ("token-2", StrOf(account, "accessToken"));
	// What the seed did not carry stays as it was stored.
	EXPECT_EQ("https://eas.example.invalid", StrOf(account, "serverUrl"));
	EXPECT_EQ("user@example.invalid", StrOf(account, "username"));
	EXPECT_EQ("LUNEOSTEST1", StrOf(account, "deviceId"));
	EXPECT_EQ("16.1", StrOf(account, "protocolVersion"));
	EXPECT_EQ("policy-9", StrOf(account, "policyKey"));
	EXPECT_EQ("F7", StrOf(account, "folderSyncKey"));

	EXPECT_EQ(1u, f.db->CallCount("GetFolders"));
	EXPECT_EQ(2u, f.client->Folders().size());
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	ASSERT_EQ(2u, f.client->syncs.size());
	EXPECT_EQ("K4", f.client->syncs[0]->LastRequest().syncKey);
	EXPECT_EQ("token-2", f.client->GetAccount()->GetAccessToken());
}

TEST(EasClientSeedTest, ASeedOverwritesOnlyWhatItCarries)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);

	boost::shared_ptr<EasAccount> seed(new EasAccount());
	seed->SetAccessToken("token-2");
	seed->SetRefreshToken("refresh-2");
	seed->SetTokenExpiry(1798459200);
	seed->SetServerUrl("https://other.example.invalid");
	seed->SetUsername("other@example.invalid");
	seed->SetDeviceId("OTHERDEVICE");
	seed->SetDeviceType("Other");
	f.client->SeedAccount(seed);
	f.Settle();

	const MojObject account = f.AccountRow();
	EXPECT_EQ("token-2", StrOf(account, "accessToken"));
	EXPECT_EQ("refresh-2", StrOf(account, "refreshToken"));
	MojInt64 expiry = 0;
	EXPECT_TRUE(account.get("tokenExpiry", expiry));
	EXPECT_EQ(1798459200, expiry);
	EXPECT_EQ("https://other.example.invalid", StrOf(account, "serverUrl"));
	EXPECT_EQ("other@example.invalid", StrOf(account, "username"));
	EXPECT_EQ("OTHERDEVICE", StrOf(account, "deviceId"));
	EXPECT_EQ("Other", StrOf(account, "deviceType"));
	EXPECT_EQ("policy-9", StrOf(account, "policyKey"));
}

// A seed with nothing in it (an accountUpdated whose token could not be
// read) leaves the stored token alone.
TEST(EasClientSeedTest, AnEmptySeedKeepsTheStoredToken)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.client->SeedAccount(boost::shared_ptr<EasAccount>(new EasAccount()));
	f.Settle();
	EXPECT_EQ("stored-token", StrOf(f.AccountRow(), "accessToken"));
	EXPECT_EQ("stored-token", f.client->GetAccount()->GetAccessToken());
	MojInt64 expiry = -1;
	EXPECT_TRUE(f.AccountRow().get("tokenExpiry", expiry));
	EXPECT_EQ(0, expiry);
}

// The same refresh on a client that is running: its folders are in memory,
// so they are not read again.
TEST(EasClientSeedTest, ATokenRefreshOnAWarmClientSyncsWithoutReadingTheFolders)
{
	ClientFixture f;
	f.FirstLogin(InboxOnly());
	f.AnswerSyncs();
	f.client->StopPing();
	ASSERT_EQ(EasClient::State_Idle, f.client->GetState());
	const size_t syncsBefore = f.client->syncs.size();
	f.db->ClearCalls();

	f.client->SeedAccount(f.NewAccount("token-2"));
	f.Settle();
	EXPECT_EQ(0u, f.db->CallCount("GetFolders"));
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	EXPECT_EQ(syncsBefore + 1, f.client->syncs.size());
	EXPECT_EQ("token-2", StrOf(f.AccountRow(), "accessToken"));
	EXPECT_EQ(1u, f.client->options.size());
}

// A database written by a build that did not de-duplicate FolderSync holds
// several records for one server folder. The client keeps one, the last.
TEST(EasClientSeedTest, DuplicateFolderRecordsAreLoadedOnce)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	f.StoreFolder("8", "Calendar", EasFolderType::DefaultCalendar, "K6");
	const MojObject newest = f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K9");
	// And one that is no folder of the server's at all.
	f.StoreFolder("", "Broken", EasFolderType::UserMail, "K1");

	f.client->SeedAccount(f.NewAccount("token-2"));
	f.Settle();
	ASSERT_EQ(2u, f.client->Folders().size());
	EXPECT_EQ(IdStr(newest), IdStr(f.client->Folder("5").GetId()));
	EXPECT_EQ("K9", f.client->Folder("5").GetSyncKey());
	EXPECT_EQ(2u, f.client->syncs.size());
}

TEST(EasClientSeedTest, AFolderListThatCannotBeReadStillEndsInASync)
{
	{
		// The request cannot be sent.
		ClientFixture f;
		f.StoreAccount("16.1", "policy-9", "F7", 15);
		f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
		f.db->RefuseNext("GetFolders", MojErrInternal);
		f.client->SeedAccount(f.NewAccount("token-2"));
		f.Settle();
		EXPECT_TRUE(f.client->Folders().empty());
		// Synced "nothing", and back to idle: not stuck.
		EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
		EXPECT_EQ(0u, f.client->syncs.size());
	}
	{
		// The database answers with an error.
		ClientFixture f;
		f.StoreAccount("16.1", "policy-9", "F7", 15);
		f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
		f.db->FailNext("GetFolders", MojErrDbFatal);
		f.client->SeedAccount(f.NewAccount("token-2"));
		f.Settle();
		EXPECT_TRUE(f.client->Folders().empty());
		EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	}
}

// A stored account whose handshake never finished: the seed finishes it,
// and the folders it then gets are synced.
TEST(EasClientSeedTest, ASeedOntoAHalfProvisionedRecordFinishesTheHandshake)
{
	ClientFixture f;
	f.StoreAccount("16.1", "", "", 15);
	f.client->SeedAccount(f.NewAccount("token-2"));
	f.Settle();
	EXPECT_EQ(EasClient::State_Provisioning, f.client->GetState());
	f.AnswerProvision();
	f.AnswerFolderSync(InboxOnly());
	EXPECT_EQ(1u, f.AccountRows().size());
	EXPECT_EQ("policy-9", StrOf(f.AccountRow(), "policyKey"));
	EXPECT_EQ(1u, f.client->Folders().size());
}

// Two seeds in a row - accountCreated and the token bridge's accountUpdated,
// or two refreshes - before the database or the Accounts service answered
// the first. Each request replaces the one before it; no slot is connected
// twice, and the account is seeded once, with the newer token.
TEST(EasClientSeedTest, ASecondSeedBeforeTheFirstIsAnsweredReplacesIt)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");

	f.client->SeedAccount(f.NewAccount("token-2"));
	f.client->SeedAccount(f.NewAccount("token-3"));
	EXPECT_EQ(0u, f.db->DoubleConnects());
	EXPECT_EQ(0u, f.bus.DoubleConnects());
	ASSERT_EQ(2u, f.bus.Count("getAccountInfo"));
	EXPECT_TRUE(f.bus.Call("getAccountInfo", 0)->Cancelled());
	EXPECT_FALSE(f.bus.Call("getAccountInfo", 1)->Cancelled());

	f.Settle();
	EXPECT_EQ("token-3", StrOf(f.AccountRow(), "accessToken"));
	EXPECT_EQ(1u, f.db->CallCount("SaveAccount"));
	EXPECT_EQ(1u, f.db->CallCount("GetFolders"));
	EXPECT_EQ(1u, f.client->syncs.size());
}

// A seed while the folder list of the seed before it is still being read.
TEST(EasClientSeedTest, ASeedWhileTheFoldersAreBeingReadReadsThemOnce)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");

	f.client->SeedAccount(f.NewAccount("token-2"));
	// The account lookup is answered; the folder lookup it started is not.
	ASSERT_TRUE(f.db->Pump());
	ASSERT_EQ(1u, f.db->CallCount("GetFolders"));
	f.client->SeedAccount(f.NewAccount("token-3"));
	f.Settle();

	EXPECT_EQ(0u, f.db->DoubleConnects());
	EXPECT_EQ(1u, f.client->Folders().size());
	EXPECT_EQ(1u, f.client->syncs.size());
	EXPECT_EQ("token-3", StrOf(f.AccountRow(), "accessToken"));
	EXPECT_EQ(1u, f.AccountRows().size());
}

TEST(EasClientSeedTest, FoldersAskedForTwiceAreLoadedOnce)
{
	ClientFixture f;
	f.MakeIdle(std::vector<ServerFolder>(), 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	// Each sync of a client that has not read its folders asks for them.
	f.client->SyncAccount();
	f.client->SyncAccount();
	EXPECT_EQ(2u, f.db->CallCount("GetFolders"));
	EXPECT_EQ(0u, f.db->DoubleConnects());
	f.Settle();
	EXPECT_EQ(1u, f.client->Folders().size());
	EXPECT_EQ(1u, f.client->syncs.size());
}

// Reading the folders syncs nothing by itself: that is for whoever asked.
TEST(EasClientSeedTest, ReadingTheFoldersAloneSyncsNothing)
{
	ClientFixture f;
	f.MakeIdle(std::vector<ServerFolder>(), 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	f.client->LoadFoldersFromDatabase();
	f.Settle();
	EXPECT_EQ(1u, f.client->Folders().size());
	EXPECT_EQ(0u, f.client->syncs.size());
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
}

// A command queued for a cold client has sent it for its account; the seed
// arrives before the answer.
TEST(EasClientSeedTest, ASeedWhileTheAccountIsBeingLoadedReplacesTheLoad)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 15);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox, "K4");
	f.client->SyncAccount();
	ASSERT_EQ(1u, f.db->CallCount("GetAccount"));

	f.client->SeedAccount(f.NewAccount("token-2"));
	EXPECT_EQ(0u, f.db->DoubleConnects());
	f.Settle();
	EXPECT_EQ("token-2", f.client->GetAccount()->GetAccessToken());
	EXPECT_EQ(1u, f.client->syncs.size());
	EXPECT_FALSE(f.client->SyncWhenReady());
}

// ---------------------------------------------------------------------------
// SeedAccountWithCredentials
// ---------------------------------------------------------------------------

TEST(EasClientCredentialsTest, TheTokenIsReadFromTheAccountsServiceThenTheAccountIsSeeded)
{
	ClientFixture f;
	boost::shared_ptr<EasAccount> account = f.NewAccount("");
	f.client->SeedAccountWithCredentials(account);

	ASSERT_EQ(1u, f.bus.Calls().size());
	BusCallPtr read = f.bus.Call("readCredentials");
	EXPECT_EQ("com.palm.service.accounts", read->service);
	EXPECT_EQ("account-1", StrOf(read->payload, "accountId"));
	EXPECT_EQ("common", StrOf(read->payload, "name"));
	// Nothing happens before the token is there.
	EXPECT_EQ(EasClient::State_NeedsAccountInfo, f.client->GetState());
	EXPECT_TRUE(f.db->Calls().empty());

	read->Reply("{\"returnValue\":true,\"credentials\":{\"accessToken\":\"token-9\",\"refreshToken\":\"refresh-9\"}}");
	EXPECT_EQ("token-9", account->GetAccessToken());
	EXPECT_EQ("refresh-9", account->GetRefreshToken());
	EXPECT_EQ(EasClient::State_GettingAccount, f.client->GetState());
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	EXPECT_EQ(1u, f.bus.Count("getAccountInfo"));

	f.Settle();
	EXPECT_EQ(EasClient::State_GettingOptions, f.client->GetState());
	EXPECT_EQ("token-9", f.client->GetAccount()->GetAccessToken());
}

TEST(EasClientCredentialsTest, ATokenWithoutARefreshTokenKeepsTheOneTheAccountHad)
{
	ClientFixture f;
	boost::shared_ptr<EasAccount> account = f.NewAccount("");
	account->SetRefreshToken("refresh-old");
	f.client->SeedAccountWithCredentials(account);
	f.bus.Call("readCredentials")->Reply("{\"credentials\":{\"accessToken\":\"token-9\",\"refreshToken\":\"\"}}");
	EXPECT_EQ("token-9", account->GetAccessToken());
	EXPECT_EQ("refresh-old", account->GetRefreshToken());
}

// Without a token there is no account to run: every shape of "no token" ends
// in an error, and none of them seeds. The client has no account yet, and
// the one without a token does not become it: nothing is saved.
TEST(EasClientCredentialsTest, WithoutATokenTheAccountIsInError)
{
	const char* const replies[] = {
		"{\"returnValue\":true}",
		"{\"returnValue\":true,\"credentials\":{}}",
		"{\"returnValue\":true,\"credentials\":{\"accessToken\":\"\"}}",
		// Not text: MojObject would gladly make "null" and "17" of these.
		"{\"returnValue\":true,\"credentials\":{\"accessToken\":null}}",
		"{\"returnValue\":true,\"credentials\":{\"accessToken\":17}}",
		"{\"returnValue\":true,\"credentials\":{\"accessToken\":{\"value\":\"token-9\"}}}",
		"{\"returnValue\":true,\"credentials\":[]}",
		"{\"returnValue\":true,\"credentials\":\"token-9\"}",
		"{\"returnValue\":true,\"credentials\":null}",
		"[]",
		"\"token-9\"",
	};
	for (size_t i = 0; i < sizeof(replies) / sizeof(replies[0]); ++i) {
		SCOPED_TRACE(replies[i]);
		ClientFixture f;
		boost::shared_ptr<EasAccount> account = f.NewAccount("");
		f.client->SeedAccountWithCredentials(account);
		f.bus.Call("readCredentials")->Reply(replies[i]);
		f.Settle();
		EXPECT_EQ(EasClient::State_Error, f.client->GetState());
		EXPECT_FALSE(f.client->GetAccount().get());
		EXPECT_TRUE(f.AccountRows().empty());
		EXPECT_EQ(0u, f.db->CallCount("GetAccount"));
		EXPECT_EQ(0u, f.bus.Count("getAccountInfo"));
		EXPECT_EQ(0u, f.client->CommandsMade());
	}
}

TEST(EasClientCredentialsTest, AFailedReadIsAnAccountError)
{
	ClientFixture f;
	boost::shared_ptr<EasAccount> account = f.NewAccount("");
	f.client->SeedAccountWithCredentials(account);
	f.bus.Call("readCredentials")->ReplyError(MojErrNotFound, "no such account");
	f.Settle();
	EXPECT_EQ(EasClient::State_Error, f.client->GetState());
	EXPECT_FALSE(f.client->GetAccount().get());
	EXPECT_FALSE(f.client->TokenReadPending());
	EXPECT_TRUE(f.AccountRows().empty());
	EXPECT_EQ(0u, f.db->CallCount("GetAccount"));

	// The request is over: a seed with a token starts the account.
	f.client->SeedAccount(f.NewAccount("token-2"));
	f.Settle();
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	EXPECT_EQ("token-2", f.client->GetAccount()->GetAccessToken());
}

TEST(EasClientCredentialsTest, ARequestThatCannotBeSentIsAnAccountError)
{
	ClientFixture f;
	boost::shared_ptr<EasAccount> account = f.NewAccount("");
	f.client->FailNextSend();
	f.client->SeedAccountWithCredentials(account);
	EXPECT_EQ(EasClient::State_Error, f.client->GetState());
	EXPECT_FALSE(f.client->GetAccount().get());
	EXPECT_FALSE(f.client->TokenReadPending());
	EXPECT_TRUE(f.AccountRows().empty());
	EXPECT_TRUE(f.bus.Calls().empty());
}

// accountUpdated twice without a token, the second before the Accounts
// service answered the first.
TEST(EasClientCredentialsTest, ASecondReadReplacesTheFirst)
{
	ClientFixture f;
	f.client->SeedAccountWithCredentials(f.NewAccount(""));
	boost::shared_ptr<EasAccount> second = f.NewAccount("");
	f.client->SeedAccountWithCredentials(second);
	EXPECT_EQ(0u, f.bus.DoubleConnects());
	ASSERT_EQ(2u, f.bus.Count("readCredentials"));
	EXPECT_TRUE(f.bus.Call("readCredentials", 0)->Cancelled());

	f.bus.Call("readCredentials", 1)->Reply("{\"credentials\":{\"accessToken\":\"token-9\"}}");
	EXPECT_EQ("token-9", second->GetAccessToken());
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
}

// ---------------------------------------------------------------------------
// EnsurePimCapabilities
// ---------------------------------------------------------------------------

TEST(EasClientCapabilitiesTest, MissingCapabilitiesAreAddedAndTheOthersKept)
{
	ClientFixture f;
	f.client->EnsurePimCapabilities();
	BusCallPtr info = f.bus.Call("getAccountInfo");
	EXPECT_EQ("com.palm.service.accounts", info->service);
	EXPECT_EQ("account-1", StrOf(info->payload, "accountId"));

	info->Reply("{\"returnValue\":true,\"result\":{\"templateId\":\"com.palm.eas\",\"capabilityProviders\":["
				"{\"id\":\"com.palm.eas.mail\",\"capability\":\"MAIL\"},"
				"{\"id\":\"com.palm.eas.contacts\",\"capability\":\"CONTACTS\"}]}}");
	ASSERT_EQ(1u, f.bus.Count("modifyAccount"));
	BusCallPtr modify = f.bus.Call("modifyAccount");
	EXPECT_EQ("com.palm.service.accounts", modify->service);
	EXPECT_EQ("account-1", StrOf(modify->payload, "accountId"));
	// modifyAccount replaces the list: what was there comes first, as it was.
	EXPECT_EQ("com.palm.eas.mail com.palm.eas.contacts com.palm.eas.calendar com.palm.eas.remotecontacts ",
			  ProviderIds(modify->payload));

	modify->Reply("{\"returnValue\":true}");
	EXPECT_EQ(EasClient::State_NeedsAccountInfo, f.client->GetState());
}

// The bridge's template names its providers after itself, and some replies
// carry the account at the top level.
TEST(EasClientCapabilitiesTest, ProviderIdsFollowTheAccountsTemplate)
{
	ClientFixture f;
	f.client->EnsurePimCapabilities();
	f.bus.Call("getAccountInfo")->Reply(
		"{\"templateId\":\"com.palm.eas.bridge\",\"capabilityProviders\":["
		"{\"id\":\"com.palm.eas.bridge.mail\",\"capability\":\"MAIL\"}]}");
	ASSERT_EQ(1u, f.bus.Count("modifyAccount"));
	EXPECT_EQ("com.palm.eas.bridge.mail com.palm.eas.bridge.calendar com.palm.eas.bridge.contacts "
			  "com.palm.eas.bridge.remotecontacts ",
			  ProviderIds(f.bus.Call("modifyAccount")->payload));
	f.bus.Call("modifyAccount")->ReplyError(MojErrInternal, "refused");
	EXPECT_EQ(EasClient::State_NeedsAccountInfo, f.client->GetState());
}

// A second seed while the Accounts service still works on the modifyAccount
// of the first.
TEST(EasClientCapabilitiesTest, ASecondChangeReplacesTheOneStillOut)
{
	ClientFixture f;
	const char* const mailOnly =
		"{\"result\":{\"templateId\":\"com.palm.eas\",\"capabilityProviders\":["
		"{\"id\":\"com.palm.eas.mail\",\"capability\":\"MAIL\"}]}}";
	f.client->EnsurePimCapabilities();
	f.bus.Last("getAccountInfo")->Reply(mailOnly);
	f.client->EnsurePimCapabilities();
	f.bus.Last("getAccountInfo")->Reply(mailOnly);
	EXPECT_EQ(0u, f.bus.DoubleConnects());
	ASSERT_EQ(2u, f.bus.Count("modifyAccount"));
	EXPECT_TRUE(f.bus.Call("modifyAccount", 0)->Cancelled());
	EXPECT_FALSE(f.bus.Call("modifyAccount", 1)->Cancelled());
}

TEST(EasClientCapabilitiesTest, AnAccountThatHasThemAllIsLeftAlone)
{
	ClientFixture f;
	f.client->EnsurePimCapabilities();
	f.bus.Call("getAccountInfo")->Reply(
		"{\"result\":{\"templateId\":\"com.palm.eas\",\"capabilityProviders\":["
		"{\"id\":\"com.palm.eas.mail\",\"capability\":\"MAIL\"},"
		"{\"id\":\"com.palm.eas.calendar\",\"capability\":\"CALENDAR\"},"
		"{\"id\":\"com.palm.eas.contacts\",\"capability\":\"CONTACTS\"},"
		"{\"id\":\"com.palm.eas.remotecontacts\",\"capability\":\"REMOTECONTACTS\"}]}}");
	EXPECT_EQ(0u, f.bus.Count("modifyAccount"));
}

// What cannot be worked out is left alone too, whatever the reply looks like.
TEST(EasClientCapabilitiesTest, AReplyThatCannotBeUsedChangesNothing)
{
	const char* const replies[] = {
		// no template to derive the ids from
		"{\"result\":{\"capabilityProviders\":[{\"id\":\"com.palm.eas.mail\",\"capability\":\"MAIL\"}]}}",
		"{\"result\":{\"templateId\":\"\",\"capabilityProviders\":[]}}",
		"{\"result\":{\"templateId\":null}}",
		"{\"result\":{\"templateId\":7}}",
		"{\"result\":{\"templateId\":[\"com.palm.eas\"]}}",
		"{}",
		"[]",
		"\"nonsense\"",
		"{\"result\":[]}",
		"{\"result\":\"nonsense\"}",
	};
	for (size_t i = 0; i < sizeof(replies) / sizeof(replies[0]); ++i) {
		SCOPED_TRACE(replies[i]);
		ClientFixture f;
		f.client->EnsurePimCapabilities();
		f.bus.Call("getAccountInfo")->Reply(replies[i]);
		EXPECT_EQ(0u, f.bus.Count("modifyAccount"));
		EXPECT_EQ(EasClient::State_NeedsAccountInfo, f.client->GetState());
	}
}

// Providers of odd shapes are skipped, not copied and not tripped over.
TEST(EasClientCapabilitiesTest, MalformedProvidersAreSkipped)
{
	ClientFixture f;
	f.client->EnsurePimCapabilities();
	f.bus.Call("getAccountInfo")->Reply(
		"{\"result\":{\"templateId\":\"com.palm.eas\",\"capabilityProviders\":["
		"\"com.palm.eas.mail\", 7, null, [], {}, {\"id\":\"\"}, {\"id\":null,\"capability\":null},"
		"{\"id\":7,\"capability\":7}, {\"id\":[\"com.palm.eas.calendar\"],\"capability\":{}},"
		"{\"capability\":\"CALENDAR\"},"
		"{\"id\":\"com.palm.eas.mail\",\"capability\":\"MAIL\"}]}}");
	ASSERT_EQ(1u, f.bus.Count("modifyAccount"));
	// CALENDAR counts as there (its provider had no id to carry over).
	EXPECT_EQ("com.palm.eas.mail com.palm.eas.contacts com.palm.eas.remotecontacts ",
			  ProviderIds(f.bus.Call("modifyAccount")->payload));
}

TEST(EasClientCapabilitiesTest, AProvidersListThatIsNoListAddsAllThree)
{
	ClientFixture f;
	f.client->EnsurePimCapabilities();
	f.bus.Call("getAccountInfo")->Reply(
		"{\"result\":{\"templateId\":\"com.palm.eas\",\"capabilityProviders\":\"none\"}}");
	ASSERT_EQ(1u, f.bus.Count("modifyAccount"));
	EXPECT_EQ("com.palm.eas.calendar com.palm.eas.contacts com.palm.eas.remotecontacts ",
			  ProviderIds(f.bus.Call("modifyAccount")->payload));
}

TEST(EasClientCapabilitiesTest, FailuresAreIgnored)
{
	ClientFixture f;
	// The account is not there yet (first login).
	f.client->EnsurePimCapabilities();
	f.bus.Call("getAccountInfo")->ReplyError(MojErrNotFound, "no such account");
	EXPECT_EQ(0u, f.bus.Count("modifyAccount"));

	// The bus refuses getAccountInfo, then modifyAccount.
	f.client->FailNextSend();
	f.client->EnsurePimCapabilities();
	EXPECT_EQ(1u, f.bus.Count("getAccountInfo"));

	f.client->EnsurePimCapabilities();
	f.client->FailNextSend();
	f.bus.Last("getAccountInfo")->Reply("{\"result\":{\"templateId\":\"com.palm.eas\"}}");
	EXPECT_EQ(0u, f.bus.Count("modifyAccount"));
	EXPECT_EQ(EasClient::State_NeedsAccountInfo, f.client->GetState());
}

TEST(EasClientCapabilitiesTest, AClientWithoutAnAccountIdAsksNothing)
{
	FakeBus bus;
	boost::shared_ptr<FakeEasDatabase> db(new FakeEasDatabase());
	MojRefCountedPtr<TestEasClient> client(new TestEasClient(MojObject(), db, bus));
	client->EnsurePimCapabilities();
	EXPECT_TRUE(bus.Calls().empty());
}

// ---------------------------------------------------------------------------
// SaveAccountToDatabase
// ---------------------------------------------------------------------------

// One record, however often it is saved: the first save creates it, the
// next ones carry its _id and are merged into it. They carry no _rev: what
// somebody else wrote in between (the email app's Account Settings) is kept,
// not a conflict that fails the save.
TEST(EasClientSaveTest, EverySaveAfterTheFirstUpdatesTheSameRecord)
{
	ClientFixture f;
	f.client->SetAccount(f.NewAccount());
	f.client->SaveAccountToDatabase();
	f.Settle();
	ASSERT_EQ(1u, f.AccountRows().size());
	EXPECT_FALSE(f.db->CallArgs("SaveAccount", 0).contains("_id"));
	EXPECT_FALSE(f.client->GetAccount()->GetId().undefined());
	const MojInt64 firstRev = f.client->GetAccount()->GetRev().intValue();
	MojObject recordId;
	ASSERT_TRUE(f.AccountRow().get("_id", recordId));
	EXPECT_EQ(f.db->Int(recordId, "_rev"), firstRev);

	f.client->GetAccount()->SetPolicyKey("policy-1");
	f.client->SaveAccountToDatabase();
	f.Settle();
	ASSERT_EQ(1u, f.AccountRows().size());
	const MojObject second = f.db->CallArgs("SaveAccount", 1);
	MojObject id;
	ASSERT_TRUE(second.get("_id", id));
	EXPECT_EQ(IdStr(f.client->GetAccount()->GetId()), IdStr(id));
	EXPECT_FALSE(second.contains("_rev"));
	EXPECT_EQ("policy-1", StrOf(f.AccountRow(), "policyKey"));
	EXPECT_GT(f.client->GetAccount()->GetRev().intValue(), firstRev);
}

// The handshake saves three times in quick succession. While a save is on
// its way the others wait and go out as one, with the _id the first got.
TEST(EasClientSaveTest, SavesDuringASaveAreFoldedIntoOne)
{
	ClientFixture f;
	f.client->SetAccount(f.NewAccount());
	f.client->SaveAccountToDatabase();
	f.client->GetAccount()->SetProtocolVersion("16.1");
	f.client->SaveAccountToDatabase();
	f.client->GetAccount()->SetPolicyKey("policy-1");
	f.client->SaveAccountToDatabase();
	f.client->GetAccount()->SetFolderSyncKey("F1");
	f.client->SaveAccountToDatabase();
	EXPECT_EQ(1u, f.db->CallCount("SaveAccount"));

	f.Settle();
	EXPECT_EQ(2u, f.db->CallCount("SaveAccount"));
	EXPECT_EQ(0u, f.db->DoubleConnects());
	ASSERT_EQ(1u, f.AccountRows().size());
	EXPECT_TRUE(f.db->CallArgs("SaveAccount", 1).contains("_id"));
	const MojObject account = f.AccountRow();
	EXPECT_EQ("16.1", StrOf(account, "protocolVersion"));
	EXPECT_EQ("policy-1", StrOf(account, "policyKey"));
	EXPECT_EQ("F1", StrOf(account, "folderSyncKey"));

	// And again, to see that the two slots keep taking turns.
	for (int round = 0; round < 3; ++round) {
		f.client->SaveAccountToDatabase();
		f.client->SaveAccountToDatabase();
		f.Settle();
	}
	EXPECT_EQ(8u, f.db->CallCount("SaveAccount"));
	EXPECT_EQ(0u, f.db->DoubleConnects());
	EXPECT_EQ(1u, f.AccountRows().size());
}

TEST(EasClientSaveTest, AFailedSaveDoesNotBlockTheNext)
{
	ClientFixture f;
	f.client->SetAccount(f.NewAccount());

	f.db->RefuseNext("SaveAccount", MojErrInternal);
	f.client->SaveAccountToDatabase();
	f.Settle();
	EXPECT_TRUE(f.AccountRows().empty());

	f.db->FailNext("SaveAccount", MojErrDbFatal);
	f.client->SaveAccountToDatabase();
	f.Settle();
	EXPECT_TRUE(f.AccountRows().empty());
	EXPECT_TRUE(f.client->GetAccount()->GetId().undefined());

	f.client->SaveAccountToDatabase();
	f.Settle();
	EXPECT_EQ(1u, f.AccountRows().size());
	EXPECT_EQ(3u, f.db->CallCount("SaveAccount"));
}

// A save that failed while others waited still lets those go out.
TEST(EasClientSaveTest, AFailedSaveStillSendsTheOneThatWaited)
{
	ClientFixture f;
	f.client->SetAccount(f.NewAccount());
	f.db->FailNext("SaveAccount", MojErrDbFatal);
	f.client->SaveAccountToDatabase();
	f.client->GetAccount()->SetPolicyKey("policy-1");
	f.client->SaveAccountToDatabase();
	f.Settle();
	ASSERT_EQ(1u, f.AccountRows().size());
	EXPECT_EQ("policy-1", StrOf(f.AccountRow(), "policyKey"));
}

TEST(EasClientSaveTest, WithoutAnAccountNothingIsSaved)
{
	ClientFixture f;
	f.client->SaveAccountToDatabase();
	f.Settle();
	EXPECT_TRUE(f.db->Calls().empty());
}

// ---------------------------------------------------------------------------
// PurgeAccountData
// ---------------------------------------------------------------------------

namespace {

// An account with two folders and mail in both, and a second account next to
// it whose data must survive.
struct PurgeFixture : public ClientFixture
{
	PurgeFixture()
	{
		StoreAccount("16.1", "policy-9", "F7");
		inbox = StoreFolder("5", "Inbox", EasFolderType::DefaultInbox);
		sent = StoreFolder("3", "Sent", EasFolderType::DefaultSent);
		PutEmail(*this, inbox, "one");
		PutEmail(*this, inbox, "two");
		PutEmail(*this, sent, "three");

		MojObject otherAccount;
		(void) otherAccount.putString("_kind", kAccountKind);
		(void) otherAccount.putString("accountId", "account-2");
		db->Put(otherAccount);
		MojObject otherFolder;
		(void) otherFolder.putString("_kind", kFolderKind);
		(void) otherFolder.putString("accountId", "account-2");
		(void) otherFolder.putString("serverId", "5");
		otherInbox = db->Put(otherFolder);
		PutEmail(*this, otherInbox, "theirs");
	}

	MojObject inbox;
	MojObject sent;
	MojObject otherInbox;
};

} // namespace

TEST(EasClientPurgeTest, AnAccountsMailFoldersAndRecordAreDeleted)
{
	PurgeFixture f;
	f.client->PurgeAccountData();
	EXPECT_EQ(1u, f.db->CallCount("GetFolders"));
	f.Settle();

	// What is left belongs to the other account.
	ASSERT_EQ(1u, f.db->Rows(kEmailKindId).size());
	EXPECT_EQ("theirs", StrOf(f.db->Rows(kEmailKindId)[0], "subject"));
	ASSERT_EQ(1u, f.db->Rows(kFolderKind).size());
	EXPECT_EQ("account-2", StrOf(f.db->Rows(kFolderKind)[0], "accountId"));
	ASSERT_EQ(1u, f.db->Rows(kAccountKind).size());
	EXPECT_EQ("account-2", StrOf(f.db->Rows(kAccountKind)[0], "accountId"));
	EXPECT_EQ(0u, f.db->DoubleConnects());
}

// The folder list is what leads to the mail. When it cannot be had, the
// folders and the account record still go.
TEST(EasClientPurgeTest, WithoutTheFolderListTheFoldersAndTheRecordStillGo)
{
	{
		PurgeFixture f;
		f.db->RefuseNext("GetFolders", MojErrInternal);
		f.client->PurgeAccountData();
		f.Settle();
		EXPECT_EQ(1u, f.db->Rows(kFolderKind).size());
		EXPECT_EQ(1u, f.db->Rows(kAccountKind).size());
		EXPECT_EQ(0u, f.db->CallCount("DeleteEmailsByFolderIds"));
	}
	{
		PurgeFixture f;
		f.db->FailNext("GetFolders", MojErrDbFatal);
		f.client->PurgeAccountData();
		f.Settle();
		EXPECT_EQ(1u, f.db->Rows(kFolderKind).size());
		EXPECT_EQ(1u, f.db->Rows(kAccountKind).size());
		// Asked to delete the mail of no folders: the mail stays.
		EXPECT_EQ(1u, f.db->CallCount("DeleteEmailsByFolderIds"));
		EXPECT_EQ(4u, f.db->Rows(kEmailKindId).size());
	}
}

// A delete that fails is logged; the others are not held up by it.
TEST(EasClientPurgeTest, AFailedDeleteDoesNotStopTheOthers)
{
	PurgeFixture f;
	f.db->FailNext("DeleteEmailsByFolderIds", MojErrDbFatal);
	f.client->PurgeAccountData();
	f.Settle();
	EXPECT_EQ(4u, f.db->Rows(kEmailKindId).size());
	EXPECT_EQ(1u, f.db->Rows(kFolderKind).size());
	EXPECT_EQ(1u, f.db->Rows(kAccountKind).size());
}

// accountDeleted delivered twice.
TEST(EasClientPurgeTest, APurgeAskedForTwiceStartsOverCleanly)
{
	{
		PurgeFixture f;
		f.client->PurgeAccountData();
		f.client->PurgeAccountData();
		f.Settle();
		EXPECT_EQ(0u, f.db->DoubleConnects());
		EXPECT_EQ(1u, f.db->Rows(kEmailKindId).size());
		EXPECT_EQ(1u, f.db->Rows(kAccountKind).size());
	}
	{
		// The second while the deletes of the first are on their way: those
		// are answered first, and their slots are free for the second round.
		PurgeFixture f;
		f.client->PurgeAccountData();
		ASSERT_TRUE(f.db->Pump());
		ASSERT_EQ(3u, f.db->Pending());
		f.client->PurgeAccountData();
		f.Settle();
		EXPECT_EQ(0u, f.db->DoubleConnects());
		EXPECT_EQ(1u, f.db->Rows(kEmailKindId).size());
		EXPECT_EQ(1u, f.db->Rows(kFolderKind).size());
		EXPECT_EQ(1u, f.db->Rows(kAccountKind).size());
	}
}

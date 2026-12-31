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


// The bus methods of com.palm.eas that deal with accounts and syncing, called
// the way the service calls them: by name, with the payload the caller sent.
// What a method starts is looked at in the client it started it on, in the
// database and on the bus; what it answers, in the message.

#include <gtest/gtest.h>
#include "dispatcher/LoopbackServer.h"
#include "dispatcher/TestDispatcher.h"
#include <glib.h>
#include <unistd.h>

namespace {

const char* const kMethods[] = {
	"accountCreated", "accountDeleted", "accountUpdated", "accountEnabled", "syncAccount",
	"accountPreferencesChanged", "syncFolder", "validateAccount", "autoDiscover", "getAuthorizeUrl", "exchangeCode",
	"downloadAttachment", "moveEmail", "deleteEmail", "sendMail", "meetingResponse", "searchGal",
	"ping", "status", "createBridgeAccount"
};
const size_t kMethodCount = sizeof(kMethods) / sizeof(kMethods[0]);

// The methods that act on one account.
const char* const kAccountMethods[] = {
	"accountCreated", "accountDeleted", "accountUpdated", "accountEnabled", "syncAccount",
	"accountPreferencesChanged", "syncFolder", "downloadAttachment", "moveEmail", "deleteEmail", "sendMail", "meetingResponse",
	"searchGal"
};
const size_t kAccountMethodCount = sizeof(kAccountMethods) / sizeof(kAccountMethods[0]);

const char* const kReadCredentialsReply =
	"{\"returnValue\":true,\"credentials\":{\"accessToken\":\"keystore-token\"}}";

// What accountCreated left in the client's account.
struct Seeded
{
	std::string server, username, domain, password, accessToken, refreshToken, deviceId, deviceType;
	MojInt64 tokenExpiry;
};

Seeded SeededBy(const std::string& payload)
{
	DispatcherFixture f;
	Seeded seeded = Seeded();
	FakeMessagePtr msg = f.Call("accountCreated", payload);
	EXPECT_TRUE(msg->Ok()) << payload;
	f.Settle();
	boost::shared_ptr<EasAccount> account = f.Client()->GetAccount();
	if (!account) {
		ADD_FAILURE() << "no account was seeded by " << payload;
		return seeded;
	}
	seeded.server = account->GetServerUrl();
	seeded.username = account->GetUsername();
	seeded.domain = account->GetDomain();
	seeded.password = account->GetPassword();
	seeded.accessToken = account->GetAccessToken();
	seeded.refreshToken = account->GetRefreshToken();
	seeded.deviceId = account->GetDeviceId();
	seeded.deviceType = account->GetDeviceType();
	seeded.tokenExpiry = account->GetTokenExpiry();
	return seeded;
}

} // namespace

// ---------------------------------------------------------------------------
// Every method, whatever it is sent
// ---------------------------------------------------------------------------

TEST(EasDispatcherTest, EveryMethodOfTheServiceIsThere)
{
	DispatcherFixture f;
	for (size_t i = 0; i < kMethodCount; ++i) {
		SCOPED_TRACE(kMethods[i]);
		FakeMessagePtr msg = f.Call(kMethods[i], "{}");
		EXPECT_EQ(MojErrNone, msg->handlerErr);
		EXPECT_EQ(1u, msg->Count());
	}
}

TEST(EasDispatcherTest, AMethodThatIsNotThereIsRefused)
{
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call("formatDevice", "{}");
	EXPECT_EQ(MojErrMethodNotFound, msg->handlerErr);
	EXPECT_TRUE(msg->Failed());
}

// A payload that is no object, or an empty one, gets its one answer from
// every method and starts nothing. (A service has aborted on "[]" before.)
TEST(EasDispatcherTest, APayloadThatIsNoObjectIsAnsweredAndStartsNothing)
{
	const char* const payloads[] = {
		"{}", "[]", "[{\"accountId\":\"account-1\"}]", "\"accountId\"", "17", "-1.5", "null", "true",
		"[[[]]]", "{\"\":{}}"
	};
	for (size_t p = 0; p < sizeof(payloads) / sizeof(payloads[0]); ++p) {
		for (size_t i = 0; i < kMethodCount; ++i) {
			SCOPED_TRACE(std::string(kMethods[i]) + " " + payloads[p]);
			DispatcherFixture f;
			FakeMessagePtr msg = f.Call(kMethods[i], payloads[p]);
			EXPECT_EQ(MojErrNone, msg->handlerErr);
			ASSERT_EQ(1u, msg->Count());
			EXPECT_TRUE(msg->Ok() || msg->Failed()) << ToJson(msg->Last());
			EXPECT_EQ(0u, f.dispatcher->ClientCount());
			EXPECT_TRUE(f.service.Requests().empty());
			EXPECT_TRUE(f.bus.Calls().empty());
			EXPECT_TRUE(f.db->Calls().empty());
		}
	}
}

// Which of them succeed on nothing at all, and which say what is missing.
TEST(EasDispatcherTest, WhatEachMethodAnswersToAnEmptyPayload)
{
	DispatcherFixture f;
	EXPECT_TRUE(f.Call("ping", "{}")->Ok());
	EXPECT_TRUE(f.Call("status", "{}")->Ok());
	EXPECT_TRUE(f.Call("autoDiscover", "{}")->Ok());
	EXPECT_TRUE(f.Call("getAuthorizeUrl", "{}")->Ok());

	FakeMessagePtr validate = f.Call("validateAccount", "{}");
	EXPECT_TRUE(validate->Failed());
	EXPECT_EQ(MailError::INTERNAL_ERROR, validate->ErrorCode());

	FakeMessagePtr exchange = f.Call("exchangeCode", "{}");
	EXPECT_TRUE(exchange->Failed());
	EXPECT_EQ("NO_CODE", exchange->ErrorText());

	FakeMessagePtr bridge = f.Call("createBridgeAccount", "{}");
	EXPECT_TRUE(bridge->Failed());
	EXPECT_EQ(MojErrInvalidArg, bridge->ErrorCode());
	EXPECT_EQ("username and accessToken are required", bridge->ErrorText());

	for (size_t i = 0; i < kAccountMethodCount; ++i) {
		SCOPED_TRACE(kAccountMethods[i]);
		FakeMessagePtr msg = f.Call(kAccountMethods[i], "{}");
		EXPECT_TRUE(msg->Failed());
		EXPECT_EQ(MojErrInvalidArg, msg->ErrorCode());
		EXPECT_EQ("Missing accountId", msg->ErrorText());
	}
}

// An account id is a string. Anything else is no account: it must not make a
// client, which would then stay for as long as the service runs.
TEST(EasDispatcherTest, AnAccountIdThatIsNotAStringIsMissing)
{
	const char* const ids[] = { "null", "17", "\"\"", "true", "{\"id\":\"account-1\"}", "[\"account-1\"]" };
	const std::string rest =
		",\"folderId\":\"folder-1\",\"destFolderId\":\"folder-2\",\"emailId\":\"email-1\",\"partId\":\"part-1\","
		"\"response\":1,\"query\":\"jo\",\"accessToken\":\"token-1\"}";
	for (size_t p = 0; p < sizeof(ids) / sizeof(ids[0]); ++p) {
		for (size_t i = 0; i < kAccountMethodCount; ++i) {
			SCOPED_TRACE(std::string(kAccountMethods[i]) + " " + ids[p]);
			DispatcherFixture f;
			FakeMessagePtr msg = f.Call(kAccountMethods[i], std::string("{\"accountId\":") + ids[p] + rest);
			ASSERT_EQ(1u, msg->Count());
			EXPECT_TRUE(msg->Failed());
			EXPECT_EQ(MojErrInvalidArg, msg->ErrorCode());
			EXPECT_EQ("Missing accountId", msg->ErrorText());
			EXPECT_EQ(0u, f.dispatcher->ClientCount());
			EXPECT_TRUE(f.service.Requests().empty());
		}
	}
}

TEST(EasDispatcherTest, PingAndAutoDiscoverAnswerAndDoNothingElse)
{
	DispatcherFixture f;
	EXPECT_EQ("{\"returnValue\":true}", ToJson(f.Call("ping", "{\"anything\":[1,2]}")->Last()));
	// Autodiscover is not implemented: the address is not looked at.
	EXPECT_EQ("{\"returnValue\":true}",
			  ToJson(f.Call("autoDiscover", "{\"emailAddress\":\"jo@example.invalid\"}")->Last()));
	EXPECT_EQ(0u, f.dispatcher->ClientCount());
}

// ---------------------------------------------------------------------------
// The clients
// ---------------------------------------------------------------------------

TEST(EasDispatcherClientTest, AnAccountHasOneClient)
{
	DispatcherFixture f;
	MojRefCountedPtr<EasClient> first = f.dispatcher->GetOrCreateClient(StrObj("account-1"));
	MojRefCountedPtr<EasClient> again = f.dispatcher->GetOrCreateClient(StrObj("account-1"));
	MojRefCountedPtr<EasClient> other = f.dispatcher->GetOrCreateClient(StrObj("account-2"));
	EXPECT_EQ(first.get(), again.get());
	EXPECT_NE(first.get(), other.get());
	EXPECT_EQ(2u, f.dispatcher->ClientCount());
	EXPECT_EQ("account-1", first->GetAccountIdString());
	EXPECT_EQ("account-2", other->GetAccountIdString());
	EXPECT_EQ(&f.service, &f.dispatcher->GetService());
	EXPECT_EQ(f.db.get(), f.dispatcher->GetDatabaseInterface().get());

	// The methods of one account all reach the same client.
	EXPECT_TRUE(f.Call("accountEnabled", "{\"accountId\":\"account-1\"}")->Ok());
	EXPECT_TRUE(f.Call("syncAccount", "{\"accountId\":\"account-1\"}")->Ok());
	EXPECT_EQ(2u, f.dispatcher->ClientCount());
	EXPECT_EQ(2, TestEasClient::Live());
}

// The seam the other tests stand on: left alone, the dispatcher makes the
// service's own client for an account.
TEST(EasDispatcherClientTest, TheDispatcherMakesRealClientsUnlessTold)
{
	boost::shared_ptr<FakeEasDatabase> db(new FakeEasDatabase());
	FakeLunaService service;
	MojRefCountedPtr<EasBusDispatcher> dispatcher(new EasBusDispatcher(service, db));
	MojRefCountedPtr<EasClient> client = dispatcher->GetOrCreateClient(StrObj("account-1"));
	ASSERT_TRUE(client.get() != NULL);
	EXPECT_TRUE(dynamic_cast<TestEasClient*>(client.get()) == NULL);
	EXPECT_EQ("account-1", client->GetAccountIdString());
	EXPECT_EQ(EasClient::State_NeedsAccountInfo, client->GetState());
	EXPECT_EQ(client.get(), dispatcher->GetOrCreateClient(StrObj("account-1")).get());
	EXPECT_EQ(0, TestEasClient::Live());
}

TEST(EasDispatcherClientTest, ARemovedClientIsGoneAndTheNextCallMakesANewOne)
{
	DispatcherFixture f;
	EasClient* first = f.dispatcher->GetOrCreateClient(StrObj("account-1")).get();
	(void) f.dispatcher->GetOrCreateClient(StrObj("account-2"));
	f.dispatcher->made.clear();
	ASSERT_EQ(2, TestEasClient::Live());

	f.dispatcher->RemoveClient(StrObj("account-1"));
	EXPECT_EQ(1u, f.dispatcher->ClientCount());
	EXPECT_EQ(1, TestEasClient::Live());
	// One that is not there.
	f.dispatcher->RemoveClient(StrObj("account-9"));
	EXPECT_EQ(1u, f.dispatcher->ClientCount());

	MojRefCountedPtr<EasClient> second = f.dispatcher->GetOrCreateClient(StrObj("account-1"));
	EXPECT_EQ(2u, f.dispatcher->ClientCount());
	EXPECT_EQ(EasClient::State_NeedsAccountInfo, second->GetState());
	(void) first;
}

// A client with a command on its way. The command refers to its client, so
// the client has to be there until the command has come back; RemoveClient()
// used to let go of it at once. It is out of the map and out of service from
// the start, and gone once the command is back and the main loop has run.
TEST(EasDispatcherClientTest, ARemovedClientIsKeptUntilItsCommandsAreBack)
{
	DispatcherFixture f;
	MojRefCountedPtr<TestPingCommand> ping;
	{
		MojRefCountedPtr<TestEasClient> client = f.PushingClient();
		ping = client->pings[0];
		f.dispatcher->RemoveClient(StrObj("account-1"));
		EXPECT_TRUE(client->IsShutdown());
		EXPECT_FALSE(client->PingActive());
	}
	f.dispatcher->made.clear();
	EXPECT_EQ(0u, f.dispatcher->ClientCount());
	EXPECT_TRUE(ping->IsTransferAborted());
	f.Settle();
	ASSERT_EQ(1, TestEasClient::Live()) << "the client went while its Ping was still out";

	// A call for the account in the meantime gets a client of its own.
	EasClient* second = f.dispatcher->GetOrCreateClient(StrObj("account-1")).get();
	f.dispatcher->made.clear();
	EXPECT_EQ(2, TestEasClient::Live());

	ping->ReplyAborted();
	EXPECT_EQ(2, TestEasClient::Live()) << "the client went under the command that was completing";
	f.Settle();
	EXPECT_EQ(1, TestEasClient::Live());
	EXPECT_EQ(second, f.dispatcher->GetOrCreateClient(StrObj("account-1")).get());
	f.dispatcher->made.clear();
}

// Two of them, one done before the other: each goes when it is done.
TEST(EasDispatcherClientTest, RemovedClientsGoOneByOneAsTheirCommandsComeBack)
{
	DispatcherFixture f;
	MojRefCountedPtr<TestPingCommand> first = f.PushingClient("account-1")->pings[0];
	MojRefCountedPtr<TestPingCommand> second = f.PushingClient("account-2")->pings[0];
	f.dispatcher->RemoveClient(StrObj("account-1"));
	f.dispatcher->RemoveClient(StrObj("account-2"));
	f.dispatcher->made.clear();
	f.Settle();
	ASSERT_EQ(2, TestEasClient::Live());

	second->ReplyAborted();
	f.Settle();
	EXPECT_EQ(1, TestEasClient::Live());
	first->ReplyAborted();
	f.Settle();
	EXPECT_EQ(0, TestEasClient::Live());
}

// The service closes with removed clients still waiting for their commands.
TEST(EasDispatcherClientTest, ClosingTheServiceLetsGoOfRemovedClientsToo)
{
	MojRefCountedPtr<TestPingCommand> ping;
	{
		DispatcherFixture f;
		ping = f.PushingClient()->pings[0];
		f.dispatcher->RemoveClient(StrObj("account-1"));
		// The fixture closes the dispatcher and checks that no client is left.
	}
	EXPECT_EQ(0, TestEasClient::Live());
}

// Closing shuts the clients down first: a Ping on the wire is held by the
// server for minutes, and close() waits for the transfers.
TEST(EasDispatcherClientTest, ClosingTheServiceStopsWhatItsClientsHaveOut)
{
	DispatcherFixture f;
	MojRefCountedPtr<TestEasClient> client = f.PushingClient();
	MojRefCountedPtr<TestPingCommand> ping = client->pings[0];
	f.dispatcher->made.clear();

	// (The fixture closes it once more, which is nothing.)
	EXPECT_EQ(MojErrNone, f.dispatcher->close());
	EXPECT_TRUE(client->IsShutdown());
	EXPECT_TRUE(ping->IsTransferAborted());
	EXPECT_FALSE(client->PingActive());
	EXPECT_EQ(0u, f.dispatcher->ClientCount());
	// The test's own references are the last.
	ping.reset();
	client.reset();
	EXPECT_EQ(0, TestEasClient::Live());
}

TEST(EasDispatcherClientTest, ClosingTheServiceLetsEveryClientGo)
{
	DispatcherFixture f;
	EXPECT_TRUE(f.Call("syncAccount", "{\"accountId\":\"account-1\"}")->Ok());
	EXPECT_TRUE(f.Call("accountCreated", "{\"accountId\":\"account-2\",\"accessToken\":\"token-2\"}")->Ok());
	f.Settle();
	f.dispatcher->made.clear();
	ASSERT_EQ(2, TestEasClient::Live());

	EXPECT_EQ(MojErrNone, f.dispatcher->close());
	f.bus.Drop();
	f.db->DropPending();
	EXPECT_EQ(0u, f.dispatcher->ClientCount());
	EXPECT_EQ(0, TestEasClient::Live());

	// And the service can be used again after it.
	EXPECT_TRUE(f.Call("syncAccount", "{\"accountId\":\"account-1\"}")->Ok());
	EXPECT_EQ(1u, f.dispatcher->ClientCount());
}

TEST(EasDispatcherClientTest, StatusListsTheClientsAndTheirStates)
{
	DispatcherFixture f;
	MojObject none = f.Call("status", "{}")->Last();
	MojInt64 count = -1;
	EXPECT_TRUE(none.get("clientCount", count));
	EXPECT_EQ(0, count);

	f.WarmClient("account-2");
	(void) f.dispatcher->GetOrCreateClient(StrObj("account-1"));
	FakeMessagePtr msg = f.Call("status", "{\"ignored\":true}");
	ASSERT_TRUE(msg->Ok());
	MojObject status = msg->Last();
	EXPECT_TRUE(status.get("clientCount", count));
	EXPECT_EQ(2, count);
	MojObject clients;
	ASSERT_TRUE(status.get("clients", clients));
	ASSERT_EQ(2u, clients.size());
	MojObject first, second;
	ASSERT_TRUE(clients.at(0, first) && clients.at(1, second));
	EXPECT_EQ("account-1", StrOf(first, "accountId"));
	EXPECT_EQ("account-2", StrOf(second, "accountId"));
	MojInt64 state = -1;
	EXPECT_TRUE(first.get("state", state));
	EXPECT_EQ(EasClient::State_NeedsAccountInfo, state);
	EXPECT_TRUE(second.get("state", state));
	EXPECT_EQ(EasClient::State_Idle, state);
	// Asking does not make clients.
	EXPECT_EQ(2u, f.dispatcher->ClientCount());
}

// ---------------------------------------------------------------------------
// accountCreated
// ---------------------------------------------------------------------------

TEST(EasDispatcherAccountTest, AccountCreatedWithATokenStartsTheHandshake)
{
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call("accountCreated",
		"{\"accountId\":\"account-1\",\"server\":\"https://mail.example.invalid\","
		"\"username\":\"jo@example.invalid\",\"accessToken\":\"token-a\",\"refreshToken\":\"refresh-a\","
		"\"deviceId\":\"DEVICE1\",\"deviceType\":\"Phone\"}");
	// Answered at once: the handshake runs after it.
	EXPECT_EQ("{\"returnValue\":true}", ToJson(msg->Last()));
	ASSERT_TRUE(f.HasClient());
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	EXPECT_EQ(0u, f.bus.Count("readCredentials"));

	f.Settle();
	MojRefCountedPtr<TestEasClient> client = f.Client();
	EXPECT_EQ(EasClient::State_GettingOptions, client->GetState());
	ASSERT_EQ(1u, client->options.size());
	EXPECT_TRUE(client->options[0]->Waiting());
	ASSERT_TRUE(client->GetAccount().get() != NULL);
	EXPECT_EQ("https://mail.example.invalid", client->GetAccount()->GetServerUrl());
	EXPECT_EQ("jo@example.invalid", client->GetAccount()->GetUsername());
	EXPECT_EQ("token-a", client->GetAccount()->GetAccessToken());
	EXPECT_EQ("refresh-a", client->GetAccount()->GetRefreshToken());
	EXPECT_EQ("DEVICE1", client->GetAccount()->GetDeviceId());
	EXPECT_EQ("Phone", client->GetAccount()->GetDeviceType());
	EXPECT_EQ(1u, msg->Count());
}

// What the Accounts service sends on onCreate once the keystore has given
// the token: the settings under config, the token under credentials.common.
TEST(EasDispatcherAccountTest, AccountCreatedReadsConfigAndCredentials)
{
	const Seeded seeded = SeededBy(
		"{\"accountId\":\"account-1\","
		"\"config\":{\"server\":\"mail.example.invalid\",\"emailAddress\":\"jo@example.invalid\","
		"\"domain\":\"CORP\",\"deviceId\":\"CONFIGDEVICE\",\"deviceType\":\"Tablet\"},"
		"\"credentials\":{\"common\":{\"accessToken\":\"token-c\",\"refreshToken\":\"refresh-c\","
		"\"expiry\":3600}}}");
	EXPECT_EQ("mail.example.invalid", seeded.server);
	// Without a user name the mail address is the user.
	EXPECT_EQ("jo@example.invalid", seeded.username);
	EXPECT_EQ("CORP", seeded.domain);
	EXPECT_EQ("token-c", seeded.accessToken);
	EXPECT_EQ("refresh-c", seeded.refreshToken);
	EXPECT_EQ(3600, seeded.tokenExpiry);
	EXPECT_EQ("CONFIGDEVICE", seeded.deviceId);
	EXPECT_EQ("Tablet", seeded.deviceType);
}

TEST(EasDispatcherAccountTest, AccountCreatedTakesEveryNameAFieldGoesBy)
{
	const char* const serverKeys[] = { "serverUrl", "server", "url", "hostname" };
	for (size_t i = 0; i < 4; ++i) {
		const std::string key = serverKeys[i];
		EXPECT_EQ("https://a.example.invalid", SeededBy(
			"{\"accountId\":\"account-1\",\"accessToken\":\"t\",\"" + key + "\":\"https://a.example.invalid\"}").server) << key;
		EXPECT_EQ("https://b.example.invalid", SeededBy(
			"{\"accountId\":\"account-1\",\"accessToken\":\"t\",\"config\":{\"" + key + "\":\"https://b.example.invalid\"}}").server) << key;
	}
	EXPECT_EQ("jo", SeededBy("{\"accountId\":\"account-1\",\"accessToken\":\"t\",\"username\":\"jo\"}").username);
	EXPECT_EQ("jo", SeededBy("{\"accountId\":\"account-1\",\"accessToken\":\"t\",\"user\":\"jo\"}").username);
	EXPECT_EQ("jo", SeededBy("{\"accountId\":\"account-1\",\"accessToken\":\"t\",\"config\":{\"username\":\"jo\"}}").username);
	EXPECT_EQ("jo", SeededBy("{\"accountId\":\"account-1\",\"accessToken\":\"t\",\"credentials\":{\"username\":\"jo\"}}").username);
	EXPECT_EQ("jo@x", SeededBy("{\"accountId\":\"account-1\",\"accessToken\":\"t\",\"email\":\"jo@x\"}").username);
	EXPECT_EQ("jo@x", SeededBy("{\"accountId\":\"account-1\",\"accessToken\":\"t\",\"config\":{\"email\":\"jo@x\"}}").username);
	EXPECT_EQ("jo@x", SeededBy("{\"accountId\":\"account-1\",\"accessToken\":\"t\",\"emailAddress\":\"jo@x\"}").username);
	// The user name wins over the address.
	EXPECT_EQ("jo", SeededBy("{\"accountId\":\"account-1\",\"accessToken\":\"t\",\"email\":\"jo@x\",\"user\":\"jo\"}").username);
	EXPECT_EQ("CORP", SeededBy("{\"accountId\":\"account-1\",\"accessToken\":\"t\",\"domain\":\"CORP\"}").domain);
	EXPECT_EQ("t2", SeededBy("{\"accountId\":\"account-1\",\"config\":{\"accessToken\":\"t2\",\"refreshToken\":\"r2\"}}").accessToken);
	EXPECT_EQ("r2", SeededBy("{\"accountId\":\"account-1\",\"config\":{\"accessToken\":\"t2\",\"refreshToken\":\"r2\"}}").refreshToken);
	// What the payload says itself comes before config and credentials.
	const Seeded both = SeededBy(
		"{\"accountId\":\"account-1\",\"accessToken\":\"outer\",\"server\":\"outer.example.invalid\","
		"\"config\":{\"accessToken\":\"inner\",\"server\":\"inner.example.invalid\"},"
		"\"credentials\":{\"common\":{\"accessToken\":\"innermost\",\"expiry\":60}}}");
	EXPECT_EQ("outer", both.accessToken);
	EXPECT_EQ("outer.example.invalid", both.server);
	EXPECT_EQ(60, both.tokenExpiry);
}

TEST(EasDispatcherAccountTest, AccountCreatedWithAPasswordSeedsWithoutAskingForAToken)
{
	const char* const payloads[] = {
		"{\"accountId\":\"account-1\",\"server\":\"mail.example.invalid\",\"username\":\"jo\",\"password\":\"secret\"}",
		"{\"accountId\":\"account-1\",\"server\":\"mail.example.invalid\",\"username\":\"jo\",\"credentials\":{\"password\":\"secret\"}}",
		"{\"accountId\":\"account-1\",\"server\":\"mail.example.invalid\",\"username\":\"jo\",\"config\":{\"password\":\"secret\"}}"
	};
	for (size_t i = 0; i < 3; ++i) {
		SCOPED_TRACE(payloads[i]);
		const Seeded seeded = SeededBy(payloads[i]);
		EXPECT_EQ("secret", seeded.password);
		EXPECT_EQ("", seeded.accessToken);
		EXPECT_EQ("mail.example.invalid", seeded.server);
	}
}

// Modern auth is Exchange Online; nobody asked the user for a server.
TEST(EasDispatcherAccountTest, WithoutAServerTheAccountIsOnExchangeOnline)
{
	EXPECT_EQ("https://outlook.office365.com",
			  SeededBy("{\"accountId\":\"account-1\",\"accessToken\":\"t\"}").server);
	EXPECT_EQ("https://outlook.office365.com",
			  SeededBy("{\"accountId\":\"account-1\",\"username\":\"jo\",\"password\":\"secret\"}").server);
}

// EAS wants a DeviceId on every request: at most 32 letters and digits, and
// the same one for the account every time, or the server sees a new device.
TEST(EasDispatcherAccountTest, TheDeviceIdIsMadeFromTheAccountId)
{
	const Seeded seeded = SeededBy("{\"accountId\":\"account-1\",\"accessToken\":\"t\"}");
	EXPECT_EQ("LUNEOSACCOUNT1", seeded.deviceId);
	EXPECT_EQ("LuneOS", seeded.deviceType);

	const std::string payload =
		"{\"accountId\":\"++Jx/e+3_bQ9zzzzzzzzzzzzzzzzzzzzzzzzzzzz\",\"accessToken\":\"t\"}";
	std::string ids[2];
	for (int i = 0; i < 2; ++i) {
		DispatcherFixture f;
		EXPECT_TRUE(f.Call("accountCreated", payload)->Ok());
		f.Settle();
		MojRefCountedPtr<TestEasClient> client = f.Client("++Jx/e+3_bQ9zzzzzzzzzzzzzzzzzzzzzzzzzzzz");
		ASSERT_TRUE(client->GetAccount().get() != NULL);
		ids[i] = client->GetAccount()->GetDeviceId();
	}
	EXPECT_EQ("LUNEOSJXE3BQ9ZZZZZZZZZZZZZZZZZZZ", ids[0]);
	EXPECT_EQ(32u, ids[0].size());
	EXPECT_EQ(ids[0], ids[1]);
}

// The usual onCreate carries no token: it is in the Accounts keystore.
TEST(EasDispatcherAccountTest, AccountCreatedWithoutATokenAsksTheAccountsService)
{
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call("accountCreated",
		"{\"accountId\":\"account-1\",\"config\":{\"server\":\"mail.example.invalid\",\"username\":\"jo\"}}");
	EXPECT_EQ("{\"returnValue\":true}", ToJson(msg->Last()));
	ASSERT_EQ(1u, f.bus.Count("readCredentials"));
	EXPECT_EQ("account-1", StrOf(f.bus.Call("readCredentials")->payload, "accountId"));
	EXPECT_EQ(0u, f.db->CallCount("GetAccount"));

	f.bus.Call("readCredentials")->Reply(kReadCredentialsReply);
	f.Settle();
	MojRefCountedPtr<TestEasClient> client = f.Client();
	EXPECT_EQ(EasClient::State_GettingOptions, client->GetState());
	ASSERT_TRUE(client->GetAccount().get() != NULL);
	EXPECT_EQ("keystore-token", client->GetAccount()->GetAccessToken());
	EXPECT_EQ("mail.example.invalid", client->GetAccount()->GetServerUrl());
	EXPECT_EQ("jo", client->GetAccount()->GetUsername());
}

// A field of the wrong type is a field that is not there: a null token must
// not be sent to the server as the token "null".
TEST(EasDispatcherAccountTest, AFieldOfTheWrongTypeIsNotThere)
{
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call("accountCreated",
		"{\"accountId\":\"account-1\",\"accessToken\":null,\"refreshToken\":17,\"password\":false,"
		"\"server\":17,\"username\":{\"name\":\"jo\"},\"domain\":[\"CORP\"],\"deviceId\":12345,"
		"\"deviceType\":null,\"config\":\"none\",\"credentials\":[1,2]}");
	EXPECT_TRUE(msg->Ok());
	// No token and no password: the keystore is asked.
	ASSERT_EQ(1u, f.bus.Count("readCredentials"));
	f.bus.Call("readCredentials")->Reply(kReadCredentialsReply);
	f.Settle();
	MojRefCountedPtr<TestEasClient> client = f.Client();
	ASSERT_TRUE(client->GetAccount().get() != NULL);
	EXPECT_EQ("keystore-token", client->GetAccount()->GetAccessToken());
	EXPECT_EQ("", client->GetAccount()->GetRefreshToken());
	EXPECT_EQ("", client->GetAccount()->GetPassword());
	EXPECT_EQ("https://outlook.office365.com", client->GetAccount()->GetServerUrl());
	EXPECT_EQ("", client->GetAccount()->GetUsername());
	EXPECT_EQ("", client->GetAccount()->GetDomain());
	EXPECT_EQ("LUNEOSACCOUNT1", client->GetAccount()->GetDeviceId());
	EXPECT_EQ("LuneOS", client->GetAccount()->GetDeviceType());
}

// ---------------------------------------------------------------------------
// accountUpdated
// ---------------------------------------------------------------------------

// The token bridge calls this with each new token, and once when it starts.
TEST(EasDispatcherAccountTest, AccountUpdatedPutsTheNewTokenInTheOneRecord)
{
	const char* const payloads[] = {
		"{\"accountId\":\"account-1\",\"accessToken\":\"token-new\",\"refreshToken\":\"refresh-new\"}",
		"{\"accountId\":\"account-1\",\"config\":{\"accessToken\":\"token-new\",\"refreshToken\":\"refresh-new\"}}",
		("{\"accountId\":\"account-1\",\"credentials\":{\"common\":{\"accessToken\":\"token-new\","
		 "\"refreshToken\":\"refresh-new\",\"expiry\":7200}}}")
	};
	for (size_t i = 0; i < 3; ++i) {
		SCOPED_TRACE(payloads[i]);
		DispatcherFixture f;
		f.StoreAccount();
		f.StoreFolder("account-1", "5", "Inbox", EasFolderType::DefaultInbox);

		FakeMessagePtr msg = f.Call("accountUpdated", payloads[i]);
		EXPECT_EQ("{\"returnValue\":true}", ToJson(msg->Last()));
		EXPECT_EQ(0u, f.bus.Count("readCredentials"));
		f.Settle();

		ASSERT_EQ(1u, f.AccountRows().size());
		EXPECT_EQ("token-new", StrOf(f.AccountRows()[0], "accessToken"));
		EXPECT_EQ("refresh-new", StrOf(f.AccountRows()[0], "refreshToken"));
		MojInt64 expiry = -1;
		(void) f.AccountRows()[0].get("tokenExpiry", expiry);
		EXPECT_EQ(i == 2 ? 7200 : 0, expiry);
		// Everything else is as it was stored: no new handshake, and the sync
		// goes on with the new token.
		MojRefCountedPtr<TestEasClient> client = f.Client();
		EXPECT_EQ(0u, client->options.size() + client->provisions.size() + client->folderSyncs.size());
		EXPECT_EQ("https://eas.example.invalid", client->GetAccount()->GetServerUrl());
		EXPECT_EQ("policy-9", client->GetAccount()->GetPolicyKey());
		EXPECT_EQ("token-new", client->GetAccount()->GetAccessToken());
		EXPECT_EQ(EasClient::State_Syncing, client->GetState());
		EXPECT_EQ(1u, client->syncs.size());
	}
}

TEST(EasDispatcherAccountTest, AccountUpdatedWithoutATokenAsksTheAccountsService)
{
	const char* const payloads[] = {
		"{\"accountId\":\"account-1\"}",
		"{\"accountId\":\"account-1\",\"accessToken\":\"\"}",
		// null is no token; taken as text it would replace a good one.
		"{\"accountId\":\"account-1\",\"accessToken\":null}",
		"{\"accountId\":\"account-1\",\"credentials\":{\"common\":{\"accessToken\":17}}}",
		"{\"accountId\":\"account-1\",\"config\":[],\"credentials\":\"none\"}"
	};
	for (size_t i = 0; i < sizeof(payloads) / sizeof(payloads[0]); ++i) {
		SCOPED_TRACE(payloads[i]);
		DispatcherFixture f;
		f.StoreAccount();
		FakeMessagePtr msg = f.Call("accountUpdated", payloads[i]);
		EXPECT_EQ("{\"returnValue\":true}", ToJson(msg->Last()));
		ASSERT_EQ(1u, f.bus.Count("readCredentials"));
		f.Settle();
		// Nothing is touched before the keystore has answered.
		EXPECT_EQ("stored-token", StrOf(f.AccountRows()[0], "accessToken"));

		f.bus.Call("readCredentials")->Reply(kReadCredentialsReply);
		f.Settle();
		ASSERT_EQ(1u, f.AccountRows().size());
		EXPECT_EQ("keystore-token", StrOf(f.AccountRows()[0], "accessToken"));
	}
}

// ---------------------------------------------------------------------------
// accountEnabled, accountDeleted
// ---------------------------------------------------------------------------

// Without a true or a false there is nothing to do: the call is answered,
// as it always was, and the account's client is as it was.
TEST(EasDispatcherAccountTest, AccountEnabledWithoutAYesOrNoChangesNothing)
{
	const char* const payloads[] = {
		"{\"accountId\":\"account-1\"}", "{\"accountId\":\"account-1\",\"enabled\":\"no\"}",
		"{\"accountId\":\"account-1\",\"enabled\":0}", "{\"accountId\":\"account-1\",\"enabled\":null}"
	};
	for (size_t i = 0; i < 4; ++i) {
		SCOPED_TRACE(payloads[i]);
		DispatcherFixture f;
		EXPECT_EQ("{\"returnValue\":true}", ToJson(f.Call("accountEnabled", payloads[i])->Last()));
		EXPECT_EQ(1u, f.dispatcher->ClientCount());
		EXPECT_EQ(EasClient::State_NeedsAccountInfo, f.Client()->GetState());
		EXPECT_TRUE(f.db->Calls().empty());
		EXPECT_TRUE(f.bus.Calls().empty());
	}
}

// enabled false: the account's push stops, and a sync that is asked for
// afterwards starts nothing.
TEST(EasDispatcherAccountTest, ADisabledAccountNeitherPushesNorSyncs)
{
	DispatcherFixture f;
	MojRefCountedPtr<TestEasClient> client = f.PushingClient();

	FakeMessagePtr msg = f.Call("accountEnabled", "{\"accountId\":\"account-1\",\"enabled\":false}");
	EXPECT_EQ("{\"returnValue\":true}", ToJson(msg->Last()));
	EXPECT_EQ(EasClient::State_Disabled, client->GetState());
	EXPECT_FALSE(client->PingActive());
	EXPECT_TRUE(client->pings[0]->IsTransferAborted());
	client->pings[0]->ReplyAborted();
	f.Settle();

	EXPECT_TRUE(f.Call("syncAccount", "{\"accountId\":\"account-1\"}")->Ok());
	f.Settle();
	EXPECT_EQ(EasClient::State_Disabled, client->GetState());
	EXPECT_EQ(1u, client->CommandsMade());
	// The same client: disabling does not let go of it.
	EXPECT_EQ(client.get(), f.Client().get());
}

// The service was started for the call: the client is made disabled, and
// reads nothing.
TEST(EasDispatcherAccountTest, AnAccountDisabledOnAFreshServiceStaysQuiet)
{
	DispatcherFixture f;
	f.StoreAccount();
	f.StoreFolder("account-1", "5", "Inbox", EasFolderType::DefaultInbox);
	EXPECT_TRUE(f.Call("accountEnabled", "{\"accountId\":\"account-1\",\"enabled\":false}")->Ok());
	EXPECT_TRUE(f.Call("syncAccount", "{\"accountId\":\"account-1\"}")->Ok());
	f.Settle();
	EXPECT_EQ(EasClient::State_Disabled, f.Client()->GetState());
	EXPECT_EQ(0u, f.db->CallCount("GetAccount"));
	EXPECT_EQ(0u, f.Client()->CommandsMade());
}

// enabled true after false: the account syncs, and pushes when that is done.
TEST(EasDispatcherAccountTest, AnAccountEnabledAgainSyncsAndPushes)
{
	DispatcherFixture f;
	MojRefCountedPtr<TestEasClient> client = f.PushingClient();
	EXPECT_TRUE(f.Call("accountEnabled", "{\"accountId\":\"account-1\",\"enabled\":false}")->Ok());
	client->pings[0]->ReplyAborted();
	f.Settle();

	FakeMessagePtr msg = f.Call("accountEnabled", "{\"accountId\":\"account-1\",\"enabled\":true}");
	EXPECT_EQ("{\"returnValue\":true}", ToJson(msg->Last()));
	f.Settle();
	EXPECT_EQ(EasClient::State_Syncing, client->GetState());
	ASSERT_EQ(1u, client->syncs.size());
	client->syncs[0]->Reply(AcceptAll(client->syncs[0]->LastRequest(), 0));
	f.Settle();
	EXPECT_EQ(EasClient::State_Pinging, client->GetState());
	EXPECT_EQ(2u, client->pings.size());
}

// enabled true on a fresh service, for an account that is stored: it is
// loaded and synced, as for a syncAccount.
TEST(EasDispatcherAccountTest, AnAccountEnabledOnAFreshServiceIsLoadedAndSynced)
{
	DispatcherFixture f;
	f.StoreAccount();
	f.StoreFolder("account-1", "5", "Inbox", EasFolderType::DefaultInbox);
	EXPECT_TRUE(f.Call("accountEnabled", "{\"accountId\":\"account-1\",\"enabled\":true}")->Ok());
	// The Accounts service says it once for each capability.
	EXPECT_TRUE(f.Call("accountEnabled", "{\"accountId\":\"account-1\",\"enabled\":true}")->Ok());
	EXPECT_TRUE(f.Call("accountEnabled", "{\"accountId\":\"account-1\",\"enabled\":true}")->Ok());
	f.Settle();
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	EXPECT_EQ(EasClient::State_Syncing, f.Client()->GetState());
	EXPECT_EQ(1u, f.Client()->syncs.size());
	EXPECT_EQ(0u, f.db->DoubleConnects());
}

TEST(EasDispatcherAccountTest, AccountDeletedRemovesTheAccountsDataAndStopsItsPush)
{
	DispatcherFixture f;
	f.StoreAccount("account-1");
	f.StoreFolder("account-1", "5", "Inbox", EasFolderType::DefaultInbox);
	f.StoreAccount("account-2");
	f.StoreFolder("account-2", "5", "Inbox", EasFolderType::DefaultInbox);

	// The account is in use: its push is running.
	MojRefCountedPtr<TestEasClient> client = f.PushingClient("account-1");
	MojRefCountedPtr<TestPingCommand> ping = client->pings[0];

	FakeMessagePtr msg = f.Call("accountDeleted", "{\"accountId\":\"account-1\"}");
	EXPECT_EQ("{\"returnValue\":true}", ToJson(msg->Last()));
	EXPECT_FALSE(client->PingActive());
	EXPECT_TRUE(client->IsShutdown());
	EXPECT_TRUE(ping->IsTransferAborted());
	// The service has no client for the account any more.
	EXPECT_EQ(0u, f.dispatcher->ClientCount());
	f.Settle();

	ASSERT_EQ(1u, f.AccountRows().size());
	EXPECT_EQ("account-2", StrOf(f.AccountRows()[0], "accountId"));
	ASSERT_EQ(1u, f.db->Rows(kFolderKind).size());
	EXPECT_EQ("account-2", StrOf(f.db->Rows(kFolderKind)[0], "accountId"));
	EXPECT_EQ(0u, f.db->DoubleConnects());

	// The Ping comes back stopped: it does not write the account again, and
	// then the client itself goes.
	ping->ReplyAborted();
	client.reset();
	f.dispatcher->made.clear();
	f.Settle();
	EXPECT_EQ(1u, f.AccountRows().size());
	EXPECT_EQ(0, TestEasClient::Live());
}

// The method returns with the deletes still out, and nothing else holds the
// client: the deletes do, until they are answered.
TEST(EasDispatcherAccountTest, ADeletedAccountsClientStaysUntilItsDataIsGone)
{
	DispatcherFixture f;
	f.StoreAccount("account-1");
	f.StoreFolder("account-1", "5", "Inbox", EasFolderType::DefaultInbox);
	(void) f.WarmClient("account-1");

	EXPECT_TRUE(f.Call("accountDeleted", "{\"accountId\":\"account-1\"}")->Ok());
	f.dispatcher->made.clear();
	EXPECT_EQ(0u, f.dispatcher->ClientCount());
	EXPECT_EQ(1, TestEasClient::Live());
	f.Settle();
	EXPECT_TRUE(f.AccountRows().empty());
	EXPECT_TRUE(f.db->Rows(kFolderKind).empty());
	EXPECT_EQ(0, TestEasClient::Live());
}

// A syncAccount that was on its way when the account was deleted: a new
// client looks for the account, finds none and syncs nothing. The one that
// stayed in the service used to sync the deleted account from memory.
TEST(EasDispatcherAccountTest, ASyncAfterTheAccountWasDeletedFindsNoAccount)
{
	DispatcherFixture f;
	f.StoreAccount("account-1");
	f.StoreFolder("account-1", "5", "Inbox", EasFolderType::DefaultInbox);
	MojRefCountedPtr<TestEasClient> old = f.PushingClient("account-1");
	EXPECT_TRUE(f.Call("accountDeleted", "{\"accountId\":\"account-1\"}")->Ok());
	old->pings[0]->ReplyAborted();
	f.Settle();

	EXPECT_TRUE(f.Call("syncAccount", "{\"accountId\":\"account-1\"}")->Ok());
	f.Settle();
	MojRefCountedPtr<TestEasClient> fresh = f.Client("account-1");
	EXPECT_NE(old.get(), fresh.get());
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	EXPECT_TRUE(fresh->syncs.empty());
	EXPECT_TRUE(fresh->pings.empty());
	EXPECT_EQ(1u, old->CommandsMade());
	EXPECT_TRUE(f.AccountRows().empty());
}

// Deleted twice (the Accounts service repeats a callback that timed out), and
// an account the service never had a client for.
TEST(EasDispatcherAccountTest, AccountDeletedTwiceAndForAnUnknownAccount)
{
	DispatcherFixture f;
	f.StoreAccount("account-1");
	EXPECT_TRUE(f.Call("accountDeleted", "{\"accountId\":\"account-1\"}")->Ok());
	EXPECT_TRUE(f.Call("accountDeleted", "{\"accountId\":\"account-1\"}")->Ok());
	EXPECT_TRUE(f.Call("accountDeleted", "{\"accountId\":\"account-7\"}")->Ok());
	f.Settle();
	EXPECT_TRUE(f.AccountRows().empty());
	EXPECT_EQ(0u, f.db->DoubleConnects());
	// Each call made a client for its purge and let go of it.
	EXPECT_EQ(0u, f.dispatcher->ClientCount());
	f.dispatcher->made.clear();
	EXPECT_EQ(0, TestEasClient::Live());
}

// ---------------------------------------------------------------------------
// syncAccount, syncFolder
// ---------------------------------------------------------------------------

// The first call after the service has started: the client is made, loads
// its account and folders, and syncs.
TEST(EasDispatcherSyncTest, SyncAccountOnAFreshServiceLoadsTheAccountAndSyncs)
{
	DispatcherFixture f;
	f.StoreAccount();
	f.StoreFolder("account-1", "5", "Inbox", EasFolderType::DefaultInbox);
	f.StoreFolder("account-1", "8", "Calendar", EasFolderType::DefaultCalendar);

	FakeMessagePtr msg = f.Call("syncAccount", "{\"accountId\":\"account-1\"}");
	EXPECT_EQ("{\"returnValue\":true}", ToJson(msg->Last()));
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	f.Settle();

	MojRefCountedPtr<TestEasClient> client = f.Client();
	EXPECT_EQ(EasClient::State_Syncing, client->GetState());
	ASSERT_EQ(2u, client->syncs.size());
	EXPECT_EQ("5", client->syncs[0]->LastRequest().collectionId);
	EXPECT_EQ("8", client->syncs[1]->LastRequest().collectionId);
	EXPECT_EQ(1u, msg->Count());
}

TEST(EasDispatcherSyncTest, SyncAccountOnARunningClientSyncsItsFolders)
{
	DispatcherFixture f;
	MojRefCountedPtr<TestEasClient> client = f.WarmClient();
	EasFolder inbox;
	inbox.SetId(f.StoreFolder("account-1", "5", "Inbox", EasFolderType::DefaultInbox));
	inbox.SetServerId("5");
	inbox.SetType(EasFolderType::DefaultInbox);
	inbox.SetSyncKey("K1");
	client->AddFolder(inbox);

	EXPECT_TRUE(f.Call("syncAccount", "{\"accountId\":\"account-1\",\"force\":true}")->Ok());
	f.Settle();
	EXPECT_EQ(EasClient::State_Syncing, client->GetState());
	ASSERT_EQ(1u, client->syncs.size());
	// A second request while the first runs adds nothing.
	EXPECT_TRUE(f.Call("syncAccount", "{\"accountId\":\"account-1\"}")->Ok());
	f.Settle();
	EXPECT_EQ(1u, client->syncs.size());
}

// The scheduled sync of an account on an interval: the activity manager
// calls syncAccount with the activity, and schedules the next one only when
// that one has been completed.
TEST(EasDispatcherSyncTest, AScheduledSyncAccountSyncsAndGivesItsActivityBack)
{
	DispatcherFixture f;
	MojRefCountedPtr<TestEasClient> client = f.WarmClient();
	EasFolder inbox;
	inbox.SetId(f.StoreFolder("account-1", "5", "Inbox", EasFolderType::DefaultInbox));
	inbox.SetServerId("5");
	inbox.SetType(EasFolderType::DefaultInbox);
	inbox.SetSyncKey("K1");
	client->AddFolder(inbox);

	EXPECT_TRUE(f.Call("syncAccount", "{\"accountId\":\"account-1\",\"$activity\":{\"activityId\":93,"
									  "\"name\":\"EAS scheduled sync\"}}")->Ok());
	f.Settle();
	EXPECT_EQ(EasClient::State_Syncing, client->GetState());
	EXPECT_EQ(1u, client->syncs.size());
	ASSERT_EQ(1u, f.bus.Count("complete"));
	MojInt64 id = 0;
	EXPECT_TRUE(f.bus.Last("complete")->payload.get("activityId", id));
	EXPECT_EQ(93, id);
	bool restart = false;
	EXPECT_TRUE(f.bus.Last("complete")->payload.get("restart", restart) && restart);

	// Asked by anyone else there is no activity to give back, and one that
	// is not an activity is none.
	EXPECT_TRUE(f.Call("syncAccount", "{\"accountId\":\"account-1\"}")->Ok());
	EXPECT_TRUE(f.Call("syncAccount", "{\"accountId\":\"account-1\",\"$activity\":17}")->Ok());
	EXPECT_TRUE(f.Call("syncAccount", "{\"accountId\":\"account-1\",\"$activity\":{\"name\":\"x\"}}")->Ok());
	EXPECT_TRUE(f.Call("syncAccount", "{\"accountId\":\"account-1\",\"$activity\":{\"activityId\":\"93\"}}")->Ok());
	EXPECT_EQ(1u, f.bus.Count("complete"));
}

// The callback of the watch on the account record's settings.
TEST(EasDispatcherSyncTest, AccountPreferencesChangedReadsTheSettingsAndGoesByThem)
{
	DispatcherFixture f;
	const MojObject recordId = f.StoreAccount();
	MojRefCountedPtr<TestEasClient> client = f.WarmClient();
	const size_t reads = f.db->CallCount("GetAccount");

	f.db->Merge(recordId, "{\"syncFrequencyMins\":30}");
	FakeMessagePtr msg = f.Call("accountPreferencesChanged", "{\"accountId\":\"account-1\"}");
	EXPECT_EQ("{\"returnValue\":true}", ToJson(msg->Last()));
	EXPECT_EQ(reads + 1, f.db->CallCount("GetAccount"));
	f.Settle();
	EXPECT_EQ(30, client->GetAccount()->GetSyncFrequency());
	EXPECT_EQ(1u, msg->Count());

	// For an account the service has no client for yet, one is made and
	// reads its account; nothing is synced.
	f.StoreAccount("account-2");
	EXPECT_TRUE(f.Call("accountPreferencesChanged", "{\"accountId\":\"account-2\"}")->Ok());
	f.Settle();
	ASSERT_TRUE(f.HasClient("account-2"));
	EXPECT_TRUE(f.Client("account-2")->HasAccount());
	EXPECT_EQ(0u, f.Client("account-2")->CommandsMade());
}

TEST(EasDispatcherSyncTest, SyncFolderSyncsTheFolderNamed)
{
	DispatcherFixture f;
	MojRefCountedPtr<TestEasClient> client = f.WarmClient();
	const char* const serverIds[] = { "5", "8" };
	MojObject ids[2];
	for (int i = 0; i < 2; ++i) {
		EasFolder folder;
		ids[i] = f.StoreFolder("account-1", serverIds[i], i == 0 ? "Inbox" : "Calendar",
							   i == 0 ? EasFolderType::DefaultInbox : EasFolderType::DefaultCalendar);
		folder.SetId(ids[i]);
		folder.SetServerId(serverIds[i]);
		folder.SetType(i == 0 ? EasFolderType::DefaultInbox : EasFolderType::DefaultCalendar);
		folder.SetSyncKey("K1");
		client->AddFolder(folder);
	}

	MojObject payload;
	(void) payload.putString("accountId", "account-1");
	(void) payload.put("folderId", ids[1]);
	FakeMessagePtr msg = f.Call("syncFolder", ToJson(payload));
	EXPECT_EQ("{\"returnValue\":true}", ToJson(msg->Last()));
	f.Settle();
	ASSERT_EQ(1u, client->syncs.size());
	EXPECT_EQ("8", client->syncs[0]->LastRequest().collectionId);
	EXPECT_EQ("K1", client->syncs[0]->Request(0).syncKey);

	// With reset the folder starts over from sync key 0.
	(void) payload.put("folderId", ids[0]);
	(void) payload.putBool("reset", true);
	EXPECT_TRUE(f.Call("syncFolder", ToJson(payload))->Ok());
	f.Settle();
	ASSERT_EQ(2u, client->syncs.size());
	EXPECT_EQ("5", client->syncs[1]->Request(0).collectionId);
	EXPECT_EQ("0", client->syncs[1]->Request(0).syncKey);
}

// db8 reads a boolean leniently: "true" and 1 reset as true does.
TEST(EasDispatcherSyncTest, SyncFolderResetsOnlyWhenResetSaysSo)
{
	const char* const resets[] = { "false", "null", "{}", "0", "\"\"", "[]", "\"true\"", "1" };
	for (size_t i = 0; i < sizeof(resets) / sizeof(resets[0]); ++i) {
		SCOPED_TRACE(resets[i]);
		DispatcherFixture f;
		MojRefCountedPtr<TestEasClient> client = f.WarmClient();
		EasFolder inbox;
		inbox.SetId(f.StoreFolder("account-1", "5", "Inbox", EasFolderType::DefaultInbox));
		inbox.SetServerId("5");
		inbox.SetType(EasFolderType::DefaultInbox);
		inbox.SetSyncKey("K1");
		client->AddFolder(inbox);

		EXPECT_TRUE(f.Call("syncFolder", std::string("{\"accountId\":\"account-1\",\"folderId\":\"5\",\"reset\":")
										 + resets[i] + "}")->Ok());
		f.Settle();
		ASSERT_EQ(1u, client->syncs.size());
		EXPECT_EQ(i < 6 ? "K1" : "0", client->syncs[0]->Request(0).syncKey);
	}
}

TEST(EasDispatcherSyncTest, SyncFolderWithoutAFolderIsRefused)
{
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call("syncFolder", "{\"accountId\":\"account-1\",\"reset\":true}");
	EXPECT_TRUE(msg->Failed());
	EXPECT_EQ(MojErrInvalidArg, msg->ErrorCode());
	EXPECT_EQ("Missing folderId", msg->ErrorText());
	EXPECT_EQ(0u, f.dispatcher->ClientCount());

	// A folder the account does not have: answered, nothing synced.
	MojRefCountedPtr<TestEasClient> client = f.WarmClient();
	EXPECT_TRUE(f.Call("syncFolder", "{\"accountId\":\"account-1\",\"folderId\":\"no-such-folder\"}")->Ok());
	EXPECT_TRUE(f.Call("syncFolder", "{\"accountId\":\"account-1\",\"folderId\":null}")->Ok());
	f.Settle();
	EXPECT_EQ(0u, client->syncs.size());
}

// ---------------------------------------------------------------------------
// createBridgeAccount
// ---------------------------------------------------------------------------

namespace {

const char* const kBridge =
	"{\"username\":\"jo@example.invalid\",\"accessToken\":\"bridge-token\",\"server\":\"https://mail.example.invalid\"}";

} // namespace

// The token bridge may not call the Accounts service's createAccount; this
// service may, and does it for the bridge.
TEST(EasDispatcherBridgeTest, CreateBridgeAccountAsksTheAccountsServiceForAnAccount)
{
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call("createBridgeAccount", kBridge);
	EXPECT_EQ(MojErrNone, msg->handlerErr);
	// The answer waits for the Accounts service.
	EXPECT_EQ(0u, msg->Count());
	EXPECT_TRUE(f.dispatcher->CreatePending());

	ASSERT_EQ(1u, f.service.Requests().size());
	const FakeLunaService::Sent sent = f.service.Request("createAccount");
	EXPECT_EQ("com.palm.service.accounts", sent.service);
	EXPECT_EQ("{\"capabilityProviders\":[{\"id\":\"com.palm.eas.mail\"}],"
			  "\"config\":{\"server\":\"https://mail.example.invalid\",\"username\":\"jo@example.invalid\"},"
			  "\"credentials\":{\"common\":{\"accessToken\":\"bridge-token\"}},"
			  "\"templateId\":\"com.palm.eas\",\"username\":\"jo@example.invalid\"}",
			  ToJson(sent.payload));
}

// The first sync starts here, with the token the bridge gave: the Accounts
// service's own onCreate callback does not reach this service.
TEST(EasDispatcherBridgeTest, TheNewAccountIsSeededAndTheCallerGetsItsId)
{
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call("createBridgeAccount", kBridge);
	f.service.Reply("createAccount", 0, "{\"returnValue\":true,\"result\":{\"_id\":\"++New/acc_1\"}}");

	EXPECT_EQ("{\"accountId\":\"++New/acc_1\",\"returnValue\":true}", ToJson(msg->Last()));
	EXPECT_EQ(1u, msg->Count());
	EXPECT_FALSE(f.dispatcher->CreatePending());
	ASSERT_TRUE(f.HasClient("++New/acc_1"));
	f.Settle();
	MojRefCountedPtr<TestEasClient> client = f.Client("++New/acc_1");
	EXPECT_EQ(EasClient::State_GettingOptions, client->GetState());
	ASSERT_TRUE(client->GetAccount().get() != NULL);
	EXPECT_EQ("https://mail.example.invalid", client->GetAccount()->GetServerUrl());
	EXPECT_EQ("jo@example.invalid", client->GetAccount()->GetUsername());
	EXPECT_EQ("bridge-token", client->GetAccount()->GetAccessToken());
	EXPECT_EQ("LUNEOSNEWACC1", client->GetAccount()->GetDeviceId());
	EXPECT_EQ("LuneOS", client->GetAccount()->GetDeviceType());
	EXPECT_EQ(0u, f.bus.Count("readCredentials"));
}

TEST(EasDispatcherBridgeTest, CreateBridgeAccountTakesBothNamesOfItsFieldsAndDefaultsTheServer)
{
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call("createBridgeAccount",
		"{\"user\":\"jo@example.invalid\",\"accessToken\":\"bridge-token\",\"serverUrl\":\"https://b.example.invalid\"}");
	MojObject config;
	ASSERT_TRUE(f.service.Request("createAccount").payload.get("config", config));
	EXPECT_EQ("https://b.example.invalid", StrOf(config, "server"));
	EXPECT_EQ("jo@example.invalid", StrOf(config, "username"));
	EXPECT_EQ("jo@example.invalid", StrOf(f.service.Request("createAccount").payload, "username"));
	f.service.Reply("createAccount", 0, "{\"returnValue\":true,\"result\":{\"_id\":\"acc-1\"}}");
	EXPECT_TRUE(msg->Ok());

	FakeMessagePtr second = f.Call("createBridgeAccount",
		"{\"username\":\"jo@example.invalid\",\"accessToken\":\"bridge-token\"}");
	ASSERT_TRUE(f.service.Request("createAccount", 1).payload.get("config", config));
	EXPECT_EQ("https://outlook.office365.com", StrOf(config, "server"));
	f.service.Reply("createAccount", 1, "{\"returnValue\":true,\"result\":{\"_id\":\"acc-2\"}}");
	f.Settle();
	EXPECT_EQ("https://outlook.office365.com", f.Client("acc-2")->GetAccount()->GetServerUrl());
}

TEST(EasDispatcherBridgeTest, CreateBridgeAccountNeedsAUserAndAToken)
{
	const char* const payloads[] = {
		"{\"username\":\"jo@example.invalid\"}",
		"{\"accessToken\":\"bridge-token\"}",
		"{\"username\":\"\",\"accessToken\":\"bridge-token\"}",
		"{\"username\":\"jo@example.invalid\",\"accessToken\":\"\"}",
		"{\"username\":\"jo@example.invalid\",\"accessToken\":null}",
		"{\"username\":17,\"accessToken\":\"bridge-token\"}",
		"{\"username\":\"jo@example.invalid\",\"accessToken\":{\"token\":\"bridge-token\"}}"
	};
	for (size_t i = 0; i < sizeof(payloads) / sizeof(payloads[0]); ++i) {
		SCOPED_TRACE(payloads[i]);
		DispatcherFixture f;
		FakeMessagePtr msg = f.Call("createBridgeAccount", payloads[i]);
		EXPECT_TRUE(msg->Failed());
		EXPECT_EQ(MojErrInvalidArg, msg->ErrorCode());
		EXPECT_EQ("username and accessToken are required", msg->ErrorText());
		EXPECT_TRUE(f.service.Requests().empty());
		EXPECT_FALSE(f.dispatcher->CreatePending());
	}
}

TEST(EasDispatcherBridgeTest, OneAccountIsCreatedAtATime)
{
	DispatcherFixture f;
	FakeMessagePtr first = f.Call("createBridgeAccount", kBridge);
	FakeMessagePtr second = f.Call("createBridgeAccount", kBridge);
	EXPECT_TRUE(second->Failed());
	EXPECT_EQ(MojErrInternal, second->ErrorCode());
	EXPECT_EQ("Another account creation is in progress", second->ErrorText());
	EXPECT_EQ(1u, f.service.Requests().size());
	EXPECT_EQ(0u, first->Count());

	// The first one is not disturbed, and after it the next is taken.
	f.service.Reply("createAccount", 0, "{\"returnValue\":true,\"result\":{\"_id\":\"acc-1\"}}");
	EXPECT_TRUE(first->Ok());
	EXPECT_EQ(1u, second->Count());
	FakeMessagePtr third = f.Call("createBridgeAccount", kBridge);
	EXPECT_EQ(0u, third->Count());
	EXPECT_EQ(2u, f.service.Requests().size());
	EXPECT_EQ(0u, f.service.Requests()[0].cancelled ? 1u : 0u);
}

// What the Accounts service refuses (an account that exists already) goes
// back to the caller in its words, and nothing is started.
TEST(EasDispatcherBridgeTest, ARefusalOfTheAccountsServiceGoesBackToTheCaller)
{
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call("createBridgeAccount", kBridge);
	f.service.Reply("createAccount", 0,
					"{\"returnValue\":false,\"errorCode\":-3963,\"errorText\":\"DUPLICATE_ACCOUNT\"}");
	ASSERT_EQ(1u, msg->Count());
	EXPECT_TRUE(msg->Failed());
	EXPECT_EQ(-3963, msg->ErrorCode());
	EXPECT_NE(std::string::npos, msg->ErrorText().find("DUPLICATE_ACCOUNT")) << msg->ErrorText();
	EXPECT_EQ(0u, f.dispatcher->ClientCount());
	EXPECT_FALSE(f.dispatcher->CreatePending());

	// A failure without a code of its own.
	FakeMessagePtr again = f.Call("createBridgeAccount", kBridge);
	f.service.Reply("createAccount", 1, "{\"returnValue\":false}");
	EXPECT_TRUE(again->Failed());
	EXPECT_EQ(MojErrUnknown, again->ErrorCode());
	EXPECT_EQ(0u, f.dispatcher->ClientCount());
}

// An answer that names no account: there is nothing to sync, and the caller
// is told so. It used to get returnValue true and no accountId.
TEST(EasDispatcherBridgeTest, AnAnswerWithoutAnAccountIdStartsNoClient)
{
	const char* const replies[] = {
		"{\"returnValue\":true}", "{\"returnValue\":true,\"result\":{}}",
		"{\"returnValue\":true,\"result\":\"created\"}", "{\"returnValue\":true,\"result\":[]}",
		"{\"returnValue\":true,\"result\":{\"_id\":\"\"}}", "{\"returnValue\":true,\"result\":{\"_id\":7}}"
	};
	for (size_t i = 0; i < sizeof(replies) / sizeof(replies[0]); ++i) {
		SCOPED_TRACE(replies[i]);
		DispatcherFixture f;
		FakeMessagePtr msg = f.Call("createBridgeAccount", kBridge);
		f.service.Reply("createAccount", 0, replies[i]);
		ASSERT_EQ(1u, msg->Count());
		EXPECT_TRUE(msg->Failed());
		EXPECT_EQ("createAccount returned no account id", msg->ErrorText());
		MojObject none;
		EXPECT_FALSE(msg->Last().get("accountId", none));
		EXPECT_EQ(0u, f.dispatcher->ClientCount());
		EXPECT_FALSE(f.dispatcher->CreatePending());
		// The next one starts clean.
		FakeMessagePtr next = f.Call("createBridgeAccount", kBridge);
		EXPECT_EQ(0u, next->Count());
		EXPECT_EQ(2u, f.service.Requests().size());
	}
}

// When the request cannot be made or sent the caller is told, and the next
// createBridgeAccount is not refused as "in progress" for ever.
TEST(EasDispatcherBridgeTest, ARequestThatCannotBeSentFailsTheCallAndFreesTheNext)
{
	for (int how = 0; how < 2; ++how) {
		SCOPED_TRACE(how);
		DispatcherFixture f;
		if (how == 0) {
			f.service.FailNextCreate();
		} else {
			f.service.FailNextSend();
		}
		FakeMessagePtr msg = f.Call("createBridgeAccount", kBridge);
		ASSERT_EQ(1u, msg->Count());
		EXPECT_TRUE(msg->Failed());
		EXPECT_EQ(MojErrInternal, msg->ErrorCode());
		EXPECT_EQ("Failed to issue createAccount", msg->ErrorText());
		EXPECT_FALSE(f.dispatcher->CreatePending());

		FakeMessagePtr next = f.Call("createBridgeAccount", kBridge);
		EXPECT_EQ(0u, next->Count());
		EXPECT_EQ(1u, f.service.Count("createAccount"));
		f.service.Reply("createAccount", 0, "{\"returnValue\":true,\"result\":{\"_id\":\"acc-1\"}}");
		EXPECT_TRUE(next->Ok());
	}
}

// The caller that went away before the Accounts service answered: the
// dispatcher still takes the answer.
TEST(EasDispatcherBridgeTest, TheAccountIsSeededEvenWhenTheCallerIsGone)
{
	DispatcherFixture f;
	f.Call("createBridgeAccount", kBridge).reset();
	f.service.Reply("createAccount", 0, "{\"returnValue\":true,\"result\":{\"_id\":\"acc-1\"}}");
	EXPECT_TRUE(f.HasClient("acc-1"));
	EXPECT_FALSE(f.dispatcher->CreatePending());
}

// ---------------------------------------------------------------------------
// A client that goes with a transfer on the wire
// ---------------------------------------------------------------------------

namespace {

// A client in push mode whose Ping is a real one, sent to a server inside
// the test that holds it the way an Exchange server holds a Ping.
MojRefCountedPtr<TestEasClient> PingOnTheWire(DispatcherFixture& f, LoopbackServer& server)
{
	server.Hold();
	MojRefCountedPtr<TestEasClient> client = f.WarmClient("account-1", server.Url());
	client->GetAccount()->SetSyncFrequency(EasAccount::SYNC_PUSH);
	EasFolder inbox;
	inbox.SetServerId("5");
	inbox.SetType(EasFolderType::DefaultInbox);
	inbox.SetSyncKey("K1");
	client->AddFolder(inbox);
	client->realPings = true;
	// Left alone, the transfer gives up after this long (seconds), not after
	// a heartbeat: a test that fails does so in reasonable time.
	client->realPingTimeout = 20;
	client->StartPing();
	EXPECT_EQ(1u, client->sentPings.size());
	return client;
}

} // namespace

// The account is deleted while its Ping is held by the server. Nothing but
// the transfer and the deletes refers to the client afterwards: the transfer
// is stopped (the server sees the connection close), comes back on the main
// loop to a client that is still there, and then the client goes.
TEST(EasDispatcherWireTest, AnAccountDeletedWithItsPingOnTheWireLetsItsClientGo)
{
	LoopbackServer server;
	DispatcherFixture f;
	f.StoreAccount("account-1");
	{
		MojRefCountedPtr<TestEasClient> client = PingOnTheWire(f, server);
		ASSERT_TRUE(WaitFor(f, [&]() { return server.Requests().size() >= 1; }));
	}

	const gint64 deleted = g_get_monotonic_time();
	EXPECT_TRUE(f.Call("accountDeleted", "{\"accountId\":\"account-1\"}")->Ok());
	f.dispatcher->made.clear();
	EXPECT_EQ(0u, f.dispatcher->ClientCount());
	EXPECT_EQ(1, TestEasClient::Live());

	ASSERT_TRUE(WaitFor(f, [&]() { return TestEasClient::Live() == 0; }));
	EXPECT_LT(g_get_monotonic_time() - deleted, 5 * G_USEC_PER_SEC);
	EXPECT_TRUE(WaitFor(f, [&]() { return server.HungUp() == 1; }));
	EXPECT_TRUE(f.AccountRows().empty());
	EXPECT_EQ(1u, server.Requests().size());
}

// The service closes with a Ping on the wire. close() waits for the
// transfers to end, so it has to end them: it used to wait out the Ping.
TEST(EasDispatcherWireTest, ClosingTheServiceEndsAPingOnTheWire)
{
	LoopbackServer server;
	DispatcherFixture f;
	{
		MojRefCountedPtr<TestEasClient> client = PingOnTheWire(f, server);
		ASSERT_TRUE(WaitFor(f, [&]() { return server.Requests().size() >= 1; }));
	}
	f.dispatcher->made.clear();

	const gint64 closing = g_get_monotonic_time();
	EXPECT_EQ(MojErrNone, f.dispatcher->close());
	EXPECT_LT(g_get_monotonic_time() - closing, 5 * G_USEC_PER_SEC);
	EXPECT_EQ(0u, f.dispatcher->ClientCount());
	// The transfer is over and waits for the main loop, with its client.
	EXPECT_EQ(1, TestEasClient::Live());
	EXPECT_TRUE(WaitFor(f, [&]() { return TestEasClient::Live() == 0; }));
	EXPECT_TRUE(WaitFor(f, [&]() { return server.HungUp() == 1; }));
}

// The same, and the dispatcher itself is gone before the main loop delivers
// the transfer: the client must not look for it.
TEST(EasDispatcherWireTest, ATransferDeliveredAfterTheDispatcherIsGoneFindsItsClient)
{
	LoopbackServer server;
	{
		DispatcherFixture f;
		MojRefCountedPtr<TestEasClient> client = PingOnTheWire(f, server);
		ASSERT_TRUE(WaitFor(f, [&]() { return server.Requests().size() >= 1; }));
		// The fixture closes and destroys the dispatcher, runs the main loop,
		// and checks that no client is left.
	}
	EXPECT_EQ(0, TestEasClient::Live());
}

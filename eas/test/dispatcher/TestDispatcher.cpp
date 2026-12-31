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


#include "dispatcher/TestDispatcher.h"
#include "data/EasAccount.h"
#include "data/EasFolder.h"
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace {

const char* const kAccountKindId = "com.palm.eas.account:1";

// rm -r
void RemoveTree(const std::string& path)
{
	DIR* dir = opendir(path.c_str());
	if (dir) {
		while (struct dirent* entry = readdir(dir)) {
			const std::string name = entry->d_name;
			if (name != "." && name != "..") {
				RemoveTree(path + "/" + name);
			}
		}
		closedir(dir);
		(void) rmdir(path.c_str());
	} else {
		(void) unlink(path.c_str());
	}
}

} // namespace

TestDispatcher::TestDispatcher(FakeLunaService& service,
							   const boost::shared_ptr<DatabaseInterface>& database,
							   FakeBus& bus, const std::string& attachmentRoot)
: EasBusDispatcher(service, database),
  m_bus(bus),
  m_root(attachmentRoot)
{
}

MojRefCountedPtr<EasClient> TestDispatcher::CreateClient(const MojObject& accountId)
{
	MojRefCountedPtr<TestEasClient> client(
		new TestEasClient(accountId, m_dbInterface, m_bus, this, &m_service));
	made[ToJson(accountId)] = client;
	return client;
}

DispatcherFixture::DispatcherFixture()
: db(new FakeEasDatabase())
{
	// In the directory the tests run in (the build directory).
	char name[] = "eas-attachments-XXXXXX";
	const char* made = mkdtemp(name);
	EXPECT_TRUE(made != NULL) << "cannot make a directory for the attachments";
	root = made ? made : "eas-attachments";

	dispatcher.reset(new TestDispatcher(service, db, bus, root));
	EXPECT_EQ(MojErrNone, dispatcher->open());
}

DispatcherFixture::~DispatcherFixture()
{
	// Whoever still waits for the bus is told it is gone; a request not
	// answered keeps its caller.
	service.FailWaiting();
	dispatcher->made.clear();
	EXPECT_EQ(MojErrNone, dispatcher->close());
	dispatcher.reset();
	bus.Drop();
	db->DropPending();
	(void) RunMainLoop();
	EXPECT_EQ(0, TestEasClient::Live()) << "a client outlived its dispatcher";
	RemoveTree(root);
}

FakeMessagePtr DispatcherFixture::Call(const std::string& method, const std::string& json)
{
	FakeMessagePtr msg(new FakeMessage(&service, method));
	MojObject payload = FromJson(json.c_str());
	msg->handlerErr = dispatcher->invoke(method.c_str(), msg.get(), payload);
	if (msg->handlerErr != MojErrNone && msg->numReplies() == 0) {
		(void) msg->replyError(msg->handlerErr);
	}
	return msg;
}

bool DispatcherFixture::HasClient(const std::string& accountId) const
{
	return dispatcher->made.count(ToJson(StrObj(accountId))) != 0;
}

MojRefCountedPtr<TestEasClient> DispatcherFixture::Client(const std::string& accountId)
{
	std::map<std::string, MojRefCountedPtr<TestEasClient> >::const_iterator it =
		dispatcher->made.find(ToJson(StrObj(accountId)));
	if (it == dispatcher->made.end()) {
		ADD_FAILURE() << "the dispatcher made no client for " << accountId;
		// One of the test's own, so that the test can go on to its end.
		return MojRefCountedPtr<TestEasClient>(new TestEasClient(StrObj(accountId), db, bus));
	}
	return it->second;
}

MojRefCountedPtr<TestEasClient> DispatcherFixture::WarmClient(const std::string& accountId,
															  const std::string& server)
{
	(void) dispatcher->GetOrCreateClient(StrObj(accountId));
	MojRefCountedPtr<TestEasClient> client = Client(accountId);
	boost::shared_ptr<EasAccount> account(new EasAccount());
	account->SetAccountId(StrObj(accountId));
	account->SetServerUrl(server);
	account->SetUsername("user@example.invalid");
	account->SetAccessToken("token-1");
	account->SetDeviceId("LUNEOSTEST1");
	account->SetDeviceType("LuneOS");
	account->SetProtocolVersion("16.1");
	account->SetPolicyKey("policy-9");
	account->SetFolderSyncKey("F1");
	account->SetSyncFrequency(15);
	client->SetAccount(account);
	client->SetState(EasClient::State_Idle);
	Settle();
	return client;
}

MojRefCountedPtr<TestEasClient> DispatcherFixture::PushingClient(const std::string& accountId)
{
	MojRefCountedPtr<TestEasClient> client = WarmClient(accountId);
	client->GetAccount()->SetSyncFrequency(EasAccount::SYNC_PUSH);
	EasFolder inbox;
	inbox.SetServerId("5");
	inbox.SetDisplayName("Inbox");
	inbox.SetType(EasFolderType::DefaultInbox);
	inbox.SetSyncKey("K1");
	client->AddFolder(inbox);
	client->StartPing();
	Settle();
	EXPECT_TRUE(client->PingActive());
	EXPECT_EQ(1u, client->pings.size());
	return client;
}

void DispatcherFixture::Settle()
{
	for (int i = 0; i < 1000; ++i) {
		const int answered = db->RunUntilIdle();
		const bool ran = RunMainLoop();
		if (answered == 0 && !ran) {
			return;
		}
	}
	ADD_FAILURE() << "the service never comes to rest";
}

MojObject DispatcherFixture::StoreAccount(const std::string& accountId, const std::string& accessToken)
{
	EasAccount account;
	account.SetAccountId(StrObj(accountId));
	account.SetServerUrl("https://eas.example.invalid");
	account.SetUsername("user@example.invalid");
	account.SetAccessToken(accessToken);
	account.SetDeviceId("LUNEOSTEST1");
	account.SetDeviceType("LuneOS");
	account.SetProtocolVersion("16.1");
	account.SetPolicyKey("policy-9");
	account.SetFolderSyncKey("F7");
	account.SetSyncFrequency(15);
	MojObject row;
	EXPECT_EQ(MojErrNone, account.ToDatabase(row));
	return db->Put(row);
}

MojObject DispatcherFixture::StoreFolder(const std::string& accountId, const std::string& serverId,
										 const std::string& name, int type)
{
	EasFolder folder;
	folder.SetServerId(serverId);
	folder.SetParentId("0");
	folder.SetDisplayName(name);
	folder.SetType(static_cast<EasFolderType::Type>(type));
	folder.SetSyncKey("K1");
	MojObject row;
	EXPECT_EQ(MojErrNone, folder.ToDatabase(row));
	(void) row.putString("accountId", accountId.c_str());
	return db->Put(row);
}

std::vector<MojObject> DispatcherFixture::AccountRows() const
{
	return db->Rows(kAccountKindId);
}

std::string ReadFile(const std::string& path)
{
	std::ifstream in(path.c_str(), std::ios::in | std::ios::binary);
	std::ostringstream data;
	data << in.rdbuf();
	return data.str();
}

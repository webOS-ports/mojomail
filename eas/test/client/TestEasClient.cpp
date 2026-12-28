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


#include "client/TestEasClient.h"
#include <gtest/gtest.h>
#include "client/CommandManager.h"
#include "data/EasAccount.h"
#include "data/EasFolder.h"
#include "wbxml/WbxmlEncoder.h"
#include <curl/curl.h>
#include <glib.h>
#include <stdexcept>

// ---------------------------------------------------------------------------
// TestOptionsCommand
// ---------------------------------------------------------------------------

TestOptionsCommand::TestOptionsCommand(EasClient& client)
: OptionsCommand(client),
  m_sent(0),
  m_answered(0)
{
}

void TestOptionsCommand::PerformTransferAsync(CURL* curl, struct curl_slist* ownedHeaders)
{
	// The transfer owns both; nothing is sent.
	if (ownedHeaders) {
		curl_slist_free_all(ownedHeaders);
	}
	curl_easy_cleanup(curl);
	EXPECT_FALSE(Waiting()) << "a request was sent while another was unanswered";
	++m_sent;
}

void TestOptionsCommand::Reply(int httpStatus, const std::vector<std::string>& headers)
{
	ASSERT_TRUE(Waiting()) << "the command is not waiting for a reply";
	m_answered = m_sent;
	m_responseHeaders = headers;
	HandleHttpResponse(httpStatus, std::vector<unsigned char>());
}

void TestOptionsCommand::ReplyVersions(const std::string& versions, const std::string& commands)
{
	std::vector<std::string> headers;
	headers.push_back("HTTP/1.1 200 OK");
	headers.push_back("MS-Server-ActiveSync: 15.20");
	headers.push_back("MS-ASProtocolVersions: " + versions);
	headers.push_back("MS-ASProtocolCommands: " + commands);
	Reply(200, headers);
}

void TestOptionsCommand::ReplyTransportError()
{
	ASSERT_TRUE(Waiting()) << "the command is not waiting for a reply";
	m_answered = m_sent;
	HandleHttpError(7, "Couldn't connect to server");
}

void TestOptionsCommand::Failure(MailError::ErrorCode error, const std::string& message)
{
	++m_failures.count;
	m_failures.code = error;
	m_failures.text = message;
	OptionsCommand::Failure(error, message);
}

// ---------------------------------------------------------------------------
// Replies
// ---------------------------------------------------------------------------

std::vector<unsigned char> ProvisionReply(int status, int policyStatus, const std::string& policyKey)
{
	WbxmlEncoder encoder;
	encoder.StartTag(EasTagCode::Provision_Provision);
	encoder.TextInt(EasTagCode::Provision_Status, status);
	encoder.StartTag(EasTagCode::Provision_Policies);
	encoder.StartTag(EasTagCode::Provision_Policy);
	encoder.Text(EasTagCode::Provision_PolicyType, "MS-EAS-Provisioning-WBXML");
	encoder.TextInt(EasTagCode::Provision_Status, policyStatus);
	if (!policyKey.empty()) {
		encoder.Text(EasTagCode::Provision_PolicyKey, policyKey);
	}
	encoder.EndTag(EasTagCode::Provision_Policy);
	encoder.EndTag(EasTagCode::Provision_Policies);
	encoder.EndTag(EasTagCode::Provision_Provision);
	return encoder.GetWbxml();
}

std::vector<unsigned char> RemoteWipeReply()
{
	WbxmlEncoder encoder;
	encoder.StartTag(EasTagCode::Provision_Provision);
	encoder.TextInt(EasTagCode::Provision_Status, 1);
	encoder.EmptyTag(EasTagCode::Provision_RemoteWipe);
	encoder.EndTag(EasTagCode::Provision_Provision);
	return encoder.GetWbxml();
}

std::vector<unsigned char> FolderSyncReply(int status, const std::string& syncKey,
										   const std::vector<ServerFolder>& adds)
{
	WbxmlEncoder encoder;
	encoder.StartTag(EasTagCode::FolderHierarchy_FolderSync);
	encoder.TextInt(EasTagCode::FolderHierarchy_Status, status);
	if (!syncKey.empty()) {
		encoder.Text(EasTagCode::FolderHierarchy_SyncKey, syncKey);
	}
	encoder.StartTag(EasTagCode::FolderHierarchy_Changes);
	encoder.TextInt(EasTagCode::FolderHierarchy_Count, static_cast<int>(adds.size()));
	for (size_t i = 0; i < adds.size(); ++i) {
		encoder.StartTag(EasTagCode::FolderHierarchy_Add);
		encoder.Text(EasTagCode::FolderHierarchy_ServerId, adds[i].serverId);
		encoder.Text(EasTagCode::FolderHierarchy_ParentId, "0");
		encoder.Text(EasTagCode::FolderHierarchy_DisplayName, adds[i].displayName);
		encoder.TextInt(EasTagCode::FolderHierarchy_Type, adds[i].type);
		encoder.EndTag(EasTagCode::FolderHierarchy_Add);
	}
	encoder.EndTag(EasTagCode::FolderHierarchy_Changes);
	encoder.EndTag(EasTagCode::FolderHierarchy_FolderSync);
	return encoder.GetWbxml();
}

std::vector<unsigned char> PingReply(int status, const std::vector<std::string>& changedFolders,
									 int heartbeat, int maxFolders)
{
	WbxmlEncoder encoder;
	encoder.StartTag(EasTagCode::Ping_Ping);
	encoder.TextInt(EasTagCode::Ping_Status, status);
	if (heartbeat > 0) {
		encoder.TextInt(EasTagCode::Ping_HeartbeatInterval, heartbeat);
	}
	if (maxFolders > 0) {
		encoder.TextInt(EasTagCode::Ping_MaxFolders, maxFolders);
	}
	if (!changedFolders.empty()) {
		encoder.StartTag(EasTagCode::Ping_Folders);
		for (size_t i = 0; i < changedFolders.size(); ++i) {
			// As a server sends it: the id is the text of <Folder>.
			encoder.Text(EasTagCode::Ping_Folder, changedFolders[i]);
		}
		encoder.EndTag(EasTagCode::Ping_Folders);
	}
	encoder.EndTag(EasTagCode::Ping_Ping);
	return encoder.GetWbxml();
}

// ---------------------------------------------------------------------------
// TestEasClient
// ---------------------------------------------------------------------------

int TestEasClient::s_live = 0;

namespace {

// A real Ping whose transfer gives up after the test's own time.
class ImpatientPingCommand : public PingCommand
{
public:
	ImpatientPingCommand(EasClient& client, long seconds) : PingCommand(client), m_seconds(seconds) {}

	virtual long GetTransferTimeoutSeconds() const { return m_seconds; }

private:
	long	m_seconds;
};

} // namespace

TestEasClient::TestEasClient(const MojObject& accountId,
							 const boost::shared_ptr<DatabaseInterface>& database,
							 FakeBus& bus, EasBusDispatcher* dispatcher, MojLunaService* service)
: EasClient(service, dispatcher, accountId, database),
  realPings(false),
  realPingTimeout(0),
  now(1000),
  realRetryTimer(false),
  m_bus(bus),
  m_failNextSend(false)
{
	++s_live;
}

void TestEasClient::ArmPingRetry(int seconds)
{
	retries.push_back(seconds);
	if (realRetryTimer) {
		EasClient::ArmPingRetry(seconds);
	}
}

TestEasClient::~TestEasClient()
{
	--s_live;
}

std::string TestEasClient::NextPending() const
{
	if (m_commandManager->GetPendingCommandCount() == 0) {
		return std::string();
	}
	return m_commandManager->Top()->Describe();
}

EasFolder TestEasClient::Folder(const std::string& serverId) const
{
	for (size_t i = 0; i < m_folders.size(); ++i) {
		if (m_folders[i].GetServerId() == serverId) {
			return m_folders[i];
		}
	}
	ADD_FAILURE() << "the client has no folder " << serverId;
	return EasFolder();
}

void TestEasClient::SendRequest(MojServiceRequest::ReplySignal::SlotRef handler, const MojChar* service,
								const MojChar* method, const MojObject& payload, MojUInt32)
{
	if (m_failNextSend) {
		m_failNextSend = false;
		throw std::runtime_error("the bus refused the request");
	}
	m_bus.Send(handler, service, method, payload);
}

MojRefCountedPtr<EasCommand> TestEasClient::CreateOptionsCommand()
{
	MojRefCountedPtr<TestOptionsCommand> command(new TestOptionsCommand(*this));
	options.push_back(command);
	return MojRefCountedPtr<EasCommand>(command.get());
}

MojRefCountedPtr<EasCommand> TestEasClient::CreateProvisionCommand()
{
	MojRefCountedPtr<TestProvisionCommand> command(new TestProvisionCommand(*this));
	provisions.push_back(command);
	return MojRefCountedPtr<EasCommand>(command.get());
}

MojRefCountedPtr<EasCommand> TestEasClient::CreateFolderSyncCommand()
{
	MojRefCountedPtr<TestFolderSyncCommand> command(new TestFolderSyncCommand(*this));
	folderSyncs.push_back(command);
	return MojRefCountedPtr<EasCommand>(command.get());
}

MojRefCountedPtr<SyncCommand> TestEasClient::CreateSyncCommand(const MojObject& folderId)
{
	TestSyncCommandPtr command(new TestSyncCommand(*this, folderId));
	syncs.push_back(command);
	return MojRefCountedPtr<SyncCommand>(command.get());
}

MojRefCountedPtr<PingCommand> TestEasClient::CreatePingCommand()
{
	if (realPings) {
		MojRefCountedPtr<PingCommand> real(realPingTimeout > 0 ? new ImpatientPingCommand(*this, realPingTimeout)
															   : new PingCommand(*this));
		sentPings.push_back(real);
		return real;
	}
	MojRefCountedPtr<TestPingCommand> command(new TestPingCommand(*this));
	pings.push_back(command);
	return MojRefCountedPtr<PingCommand>(command.get());
}

bool RunMainLoop()
{
	bool ran = false;
	for (int i = 0; i < 1000 && g_main_context_iteration(NULL, FALSE); ++i) {
		ran = true;
	}
	return ran;
}

// ---------------------------------------------------------------------------
// ClientFixture
// ---------------------------------------------------------------------------

std::vector<ServerFolder> MailboxFolders()
{
	std::vector<ServerFolder> folders;
	folders.push_back(ServerFolder("5", "Inbox", EasFolderType::DefaultInbox));
	folders.push_back(ServerFolder("8", "Calendar", EasFolderType::DefaultCalendar));
	folders.push_back(ServerFolder("9", "Contacts", EasFolderType::DefaultContacts));
	folders.push_back(ServerFolder("7", "Tasks", EasFolderType::DefaultTasks));
	folders.push_back(ServerFolder("10", "Notes", EasFolderType::DefaultNotes));
	return folders;
}

std::vector<ServerFolder> InboxOnly()
{
	return std::vector<ServerFolder>(1, ServerFolder("5", "Inbox", EasFolderType::DefaultInbox));
}

ClientFixture::ClientFixture()
: accountId(StrObj("account-1")),
  db(new FakeEasDatabase())
{
	client = NewClient();
}

ClientFixture::~ClientFixture()
{
	// The commands point at their client: they go before it does, and the
	// answers they still wait for are never given.
	client.reset();
	bus.Drop();
	db->DropPending();
}

MojRefCountedPtr<TestEasClient> ClientFixture::NewClient()
{
	return MojRefCountedPtr<TestEasClient>(new TestEasClient(accountId, db, bus));
}

void ClientFixture::Settle()
{
	for (int i = 0; i < 1000; ++i) {
		const int answered = db->RunUntilIdle();
		const bool ran = RunMainLoop();
		if (answered == 0 && !ran) {
			return;
		}
	}
	ADD_FAILURE() << "the client never comes to rest";
}

boost::shared_ptr<EasAccount> ClientFixture::NewAccount(const std::string& accessToken) const
{
	boost::shared_ptr<EasAccount> account(new EasAccount());
	account->SetAccountId(accountId);
	account->SetServerUrl("https://eas.example.invalid");
	account->SetUsername("user@example.invalid");
	account->SetAccessToken(accessToken);
	account->SetDeviceId("LUNEOSTEST1");
	account->SetDeviceType("LuneOS");
	return account;
}

MojObject ClientFixture::StoreAccount(const std::string& protocolVersion, const std::string& policyKey,
									  const std::string& folderSyncKey, int syncFrequencyMins)
{
	boost::shared_ptr<EasAccount> account = NewAccount("stored-token");
	account->SetProtocolVersion(protocolVersion);
	account->SetPolicyKey(policyKey);
	account->SetFolderSyncKey(folderSyncKey);
	account->SetSyncFrequency(syncFrequencyMins);
	MojObject row;
	EXPECT_EQ(MojErrNone, account->ToDatabase(row));
	return db->Put(row);
}

MojObject ClientFixture::StoreFolder(const std::string& serverId, const std::string& name, int type,
									 const std::string& syncKey)
{
	EasFolder folder;
	folder.SetServerId(serverId);
	folder.SetParentId("0");
	folder.SetDisplayName(name);
	folder.SetType(static_cast<EasFolderType::Type>(type));
	folder.SetSyncKey(syncKey);
	MojObject row;
	EXPECT_EQ(MojErrNone, folder.ToDatabase(row));
	(void) row.put("accountId", accountId);
	return db->Put(row);
}

std::vector<MojObject> ClientFixture::AccountRows() const
{
	return db->Rows("com.palm.eas.account:1");
}

MojObject ClientFixture::AccountRow() const
{
	const std::vector<MojObject> rows = AccountRows();
	EXPECT_EQ(1u, rows.size()) << "account records";
	return rows.empty() ? MojObject() : rows[0];
}

void ClientFixture::AnswerOptions(const std::string& versions)
{
	ASSERT_FALSE(client->options.empty()) << "no OPTIONS was made";
	client->options.back()->ReplyVersions(versions);
	Settle();
}

void ClientFixture::AnswerProvision(const std::string& policyKey)
{
	ASSERT_FALSE(client->provisions.empty()) << "no Provision was made";
	MojRefCountedPtr<TestProvisionCommand> provision = client->provisions.back();
	// The policy and a temporary key, then the key that counts.
	provision->Reply(ProvisionReply(1, 1, "temp-" + policyKey));
	Settle();
	provision->Reply(ProvisionReply(1, 1, policyKey));
	Settle();
}

void ClientFixture::AnswerFolderSync(const std::vector<ServerFolder>& folders, const std::string& syncKey)
{
	ASSERT_FALSE(client->folderSyncs.empty()) << "no FolderSync was made";
	client->folderSyncs.back()->Reply(FolderSyncReply(1, syncKey, folders));
	Settle();
}

void ClientFixture::FirstLogin(const std::vector<ServerFolder>& folders)
{
	client->SeedAccount(NewAccount());
	Settle();
	AnswerOptions();
	AnswerProvision();
	AnswerFolderSync(folders);
}

void ClientFixture::AnswerSyncs(const SyncServer& server)
{
	Settle();
	for (int round = 0; round < 1000; ++round) {
		bool answered = false;
		// By index: an answer can make the client queue another Sync.
		for (size_t i = 0; i < client->syncs.size(); ++i) {
			TestSyncCommandPtr sync = client->syncs[i];
			if (sync->Waiting()) {
				sync->Reply(server(sync->LastRequest(), sync->Requests().size() - 1));
				Settle();
				answered = true;
			}
		}
		if (!answered) {
			return;
		}
	}
	ADD_FAILURE() << "the syncs never end";
}

void ClientFixture::MakeIdle(const std::vector<ServerFolder>& folders, int syncFrequencyMins)
{
	boost::shared_ptr<EasAccount> account = NewAccount();
	account->SetProtocolVersion("16.1");
	account->SetPolicyKey("policy-9");
	account->SetFolderSyncKey("F1");
	account->SetSyncFrequency(syncFrequencyMins);
	client->SetAccount(account);
	for (size_t i = 0; i < folders.size(); ++i) {
		EasFolder folder;
		folder.SetId(StoreFolder(folders[i].serverId, folders[i].displayName, folders[i].type));
		folder.SetServerId(folders[i].serverId);
		folder.SetDisplayName(folders[i].displayName);
		folder.SetType(static_cast<EasFolderType::Type>(folders[i].type));
		folder.SetSyncKey("K1");
		client->AddFolder(folder);
	}
	client->SetState(EasClient::State_Idle);
	Settle();
}

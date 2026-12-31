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


#ifndef TESTEASCLIENT_H_
#define TESTEASCLIENT_H_

// An EasClient whose state machine is the real one and runs for real, with
// what is outside the process taken away: the commands it makes keep their
// requests for the test to answer, its calls to other services go to a
// FakeBus, and its database is a FakeEasDatabase. (MockEasClient, which the
// SyncCommand tests use, is the opposite: it cuts the state machine out.)

#include <gtest/gtest.h>
#include "EasClient.h"
#include "client/FakeBus.h"
#include "commands/FolderSyncCommand.h"
#include "commands/OptionsCommand.h"
#include "commands/PingCommand.h"
#include "commands/ProvisionCommand.h"
#include "commands/SyncTestSupport.h"
#include "data/FakeEasDatabase.h"
#include <boost/shared_ptr.hpp>
#include <string>
#include <vector>

// What a test command remembers of Failure().
struct CommandFailures
{
	CommandFailures() : count(0), code(MailError::NONE) {}

	int						count;
	MailError::ErrorCode	code;
	std::string				text;
};

// A command of type COMMAND that keeps the bodies it would have POSTed and is
// answered by the test.
template <class COMMAND>
class Answered : public COMMAND
{
public:
	explicit Answered(EasClient& client) : COMMAND(client), m_answered(0) {}

	const std::vector<std::vector<unsigned char> >& Bodies() const { return m_bodies; }
	size_t Sent() const { return m_bodies.size(); }
	bool Waiting() const { return m_answered < m_bodies.size(); }
	// The newest request, parsed. Fails the test when there is none.
	WbxmlNode Request() const
	{
		WbxmlNode root;
		if (m_bodies.empty()) {
			ADD_FAILURE() << "the command sent no request";
		} else {
			EXPECT_TRUE(ParseWbxml(m_bodies.back(), root));
		}
		return root;
	}

	void Reply(int httpStatus, const std::vector<unsigned char>& body)
	{
		ASSERT_TRUE(Waiting()) << "the command is not waiting for a reply";
		m_answered = m_bodies.size();
		if (this->IsTransferAborted()) {
			// The answer crossed the cancel: the transfer's completion finds
			// the command cancelled and does not look at it.
			this->OnTransferComplete(CURLE_OK, httpStatus);
			return;
		}
		this->HandleHttpResponse(httpStatus, body);
	}
	// The transfer comes back the way a cancelled one does: stopped by the
	// progress callback, with no answer.
	void ReplyAborted()
	{
		ASSERT_TRUE(Waiting()) << "the command is not waiting for a reply";
		ASSERT_TRUE(this->IsTransferAborted()) << "nothing cancelled the transfer";
		m_answered = m_bodies.size();
		this->OnTransferComplete(CURLE_ABORTED_BY_CALLBACK, 0);
	}
	void Reply(const std::vector<unsigned char>& body) { Reply(200, body); }
	void ReplyHttp(int httpStatus) { Reply(httpStatus, std::vector<unsigned char>()); }
	void ReplyTransportError()
	{
		ASSERT_TRUE(Waiting()) << "the command is not waiting for a reply";
		m_answered = m_bodies.size();
		// What OnTransferComplete() does with a curl error (CURLE_COULDNT_CONNECT).
		this->HandleHttpError(7, "Couldn't connect to server");
	}

	const CommandFailures& Failures() const { return m_failures; }
	bool Failed() const { return m_failures.count > 0; }

	virtual void Failure(MailError::ErrorCode error, const std::string& message)
	{
		++m_failures.count;
		m_failures.code = error;
		m_failures.text = message;
		COMMAND::Failure(error, message);
	}

protected:
	// The seam: what would have been POSTed.
	virtual void SendRequest(const std::vector<unsigned char>& body, const std::string& contentType)
	{
		EXPECT_EQ("application/vnd.ms-sync.wbxml", contentType);
		EXPECT_FALSE(Waiting()) << "a request was sent while another was unanswered";
		m_bodies.push_back(body);
	}

private:
	std::vector<std::vector<unsigned char> >	m_bodies;
	size_t										m_answered;
	CommandFailures								m_failures;
};

typedef Answered<ProvisionCommand> TestProvisionCommand;
typedef Answered<FolderSyncCommand> TestFolderSyncCommand;
typedef Answered<PingCommand> TestPingCommand;

// OPTIONS has no body and its answer is in the headers; the real Run() builds
// the request, and the transfer it hands over stays here.
class TestOptionsCommand : public OptionsCommand
{
public:
	explicit TestOptionsCommand(EasClient& client);

	size_t Sent() const { return m_sent; }
	bool Waiting() const { return m_answered < m_sent; }

	// Answer with these response headers ("Name: value").
	void Reply(int httpStatus, const std::vector<std::string>& headers);
	// 200 with the versions and commands a server offers.
	void ReplyVersions(const std::string& versions, const std::string& commands = "Sync,Ping,Search");
	void ReplyTransportError();

	const CommandFailures& Failures() const { return m_failures; }
	bool Failed() const { return m_failures.count > 0; }

	virtual void Failure(MailError::ErrorCode error, const std::string& message);

protected:
	virtual void PerformTransferAsync(CURL* curl, struct curl_slist* ownedHeaders);

private:
	size_t			m_sent;
	size_t			m_answered;
	CommandFailures	m_failures;
};

// Bodies of the replies a server gives.
std::vector<unsigned char> ProvisionReply(int status, int policyStatus, const std::string& policyKey);
std::vector<unsigned char> RemoteWipeReply();

struct ServerFolder
{
	ServerFolder(const std::string& id, const std::string& name, int folderType)
	: serverId(id), displayName(name), type(folderType) {}

	std::string	serverId;
	std::string	displayName;
	int			type;
};

std::vector<unsigned char> FolderSyncReply(int status, const std::string& syncKey,
										   const std::vector<ServerFolder>& adds);
std::vector<unsigned char> PingReply(int status,
									 const std::vector<std::string>& changedFolders = std::vector<std::string>(),
									 int heartbeat = 0, int maxFolders = 0);

class TestEasClient : public EasClient
{
public:
	TestEasClient(const MojObject& accountId, const boost::shared_ptr<DatabaseInterface>& database,
				  FakeBus& bus, EasBusDispatcher* dispatcher = NULL, MojLunaService* service = NULL);
	virtual ~TestEasClient();

	// Clients that exist right now, in the whole process.
	static int Live() { return s_live; }

	// The commands the state machine made, oldest first.
	std::vector<MojRefCountedPtr<TestOptionsCommand> >		options;
	std::vector<MojRefCountedPtr<TestProvisionCommand> >	provisions;
	std::vector<MojRefCountedPtr<TestFolderSyncCommand> >	folderSyncs;
	std::vector<TestSyncCommandPtr>							syncs;
	std::vector<MojRefCountedPtr<TestPingCommand> >			pings;
	// Make PingCommands that really send (to the account's server, which the
	// test points at a LoopbackServer); they are kept here instead.
	bool													realPings;
	// The time such a Ping's transfer may take, in seconds; 0 for its own.
	long													realPingTimeout;
	std::vector<MojRefCountedPtr<PingCommand> >				sentPings;
	size_t CommandsMade() const
	{
		return options.size() + provisions.size() + folderSyncs.size() + syncs.size() + pings.size();
	}

	int Pending() { return m_commandManager->GetPendingCommandCount(); }
	int Active() { return m_commandManager->GetActiveCommandCount(); }
	// The command that runs next.
	std::string NextPending() const;

	const std::vector<EasFolder>& Folders() const { return m_folders; }
	// A folder by server id; fails the test when the client has none.
	EasFolder Folder(const std::string& serverId) const;
	void AddFolder(const EasFolder& folder) { m_folders.push_back(folder); m_foldersLoaded = true; }
	bool PingActive() const { return m_pingActive; }
	bool PushWanted() const { return m_pushWanted; }
	bool RetryPending() const { return m_pingRetryPending; }
	int Heartbeat() const { return m_pingHeartbeat; }
	bool PushErrorReported() const { return m_pushErrorReported; }

	// The time the client measures a Ping's answer with, in seconds. It
	// stands still unless the test moves it: an answer given without
	// moving it came "at once".
	gint64 now;
	// A whole heartbeat goes by.
	void HeartbeatPasses() { now += 600; }
	// The waits the client asked for before its next Ping, in seconds,
	// oldest first. The wait is over when the test calls PingRetryDue().
	std::vector<int> retries;
	// Use the client's own timer instead, with waits that start at one second.
	bool realRetryTimer;
	using EasClient::PingRetryDue;
	bool SyncWhenReady() const { return m_syncAfterFolderSync; }
	// SeedAccountWithCredentials() is waiting for the Accounts service.
	bool TokenReadPending() const { return m_credentialsAccount.get() != NULL; }
	std::string FolderSyncKey() const { return m_folderSyncKey; }
	std::string StateName() { return GetStateName(GetState()); }

	// What the dispatcher, the commands and the timers reach from outside the
	// class is public already; these are the steps in between.
	using EasClient::GetAccountFromDatabase;
	using EasClient::SaveAccountToDatabase;
	using EasClient::EnsurePimCapabilities;
	using EasClient::RunOptionsCommand;
	using EasClient::RunProvisionCommand;
	using EasClient::RunFolderSyncCommand;
	using EasClient::QueueSyncCommands;
	using EasClient::QueuePingCommand;
	using EasClient::CancelPingCommand;

	// BusClient: to the FakeBus instead of a MojService.
	virtual void SendRequest(MojServiceRequest::ReplySignal::SlotRef handler, const MojChar* service,
							 const MojChar* method, const MojObject& payload, MojUInt32 numReplies = 1);
	// The next SendRequest() throws, as BusClient's does when the bus refuses.
	void FailNextSend() { m_failNextSend = true; }

protected:
	virtual MojRefCountedPtr<EasCommand> CreateOptionsCommand();
	virtual MojRefCountedPtr<EasCommand> CreateProvisionCommand();
	virtual MojRefCountedPtr<EasCommand> CreateFolderSyncCommand();
	virtual MojRefCountedPtr<SyncCommand> CreateSyncCommand(const MojObject& folderId);
	virtual MojRefCountedPtr<PingCommand> CreatePingCommand();
	virtual void ArmPingRetry(int seconds);
	virtual int PingRetryBaseSeconds() const { return realRetryTimer ? 1 : EasClient::PingRetryBaseSeconds(); }
	virtual gint64 MonotonicSeconds() const { return now; }

private:
	static int	s_live;

	FakeBus&	m_bus;
	bool		m_failNextSend;
};

// Run what the main loop has waiting (the command manager schedules its runs
// and its cleanup there). True when something ran.
bool RunMainLoop();

// An account, its database, the bus and a client for it.
class ClientFixture
{
public:
	ClientFixture();
	~ClientFixture();

	// A second client for the same account, database and bus.
	MojRefCountedPtr<TestEasClient> NewClient();

	// Answer the database and run the main loop until both have nothing left.
	void Settle();

	// An account as accountCreated builds it: server, user, device and token.
	boost::shared_ptr<EasAccount> NewAccount(const std::string& accessToken = "token-1") const;
	// The account record as an earlier run left it. Returns its _id.
	MojObject StoreAccount(const std::string& protocolVersion, const std::string& policyKey,
						   const std::string& folderSyncKey, int syncFrequencyMins = EasAccount::SYNC_PUSH);
	// A folder record of the account. Returns its _id.
	MojObject StoreFolder(const std::string& serverId, const std::string& name, int type,
						  const std::string& syncKey = "K1");
	// The account's rows in the database (one, unless something duplicated it).
	std::vector<MojObject> AccountRows() const;
	MojObject AccountRow() const;

	// The server's side of the handshake, a step each; each fails the test
	// when the client is not waiting for that answer.
	void AnswerOptions(const std::string& versions = "14.1,16.1");
	void AnswerProvision(const std::string& policyKey = "policy-9");
	void AnswerFolderSync(const std::vector<ServerFolder>& folders, const std::string& syncKey = "F1");
	// Seed a new account and answer the whole handshake.
	void FirstLogin(const std::vector<ServerFolder>& folders);
	// Answer every Sync the client has waiting, and those that follow, from
	// server until none waits.
	void AnswerSyncs(const SyncServer& server = AcceptAll);
	// A client that is past the handshake without having talked to anyone:
	// account in hand, the folders known, idle.
	void MakeIdle(const std::vector<ServerFolder>& folders, int syncFrequencyMins = EasAccount::SYNC_PUSH);

	MojObject							accountId;
	boost::shared_ptr<FakeEasDatabase>	db;
	FakeBus								bus;
	MojRefCountedPtr<TestEasClient>		client;
};

// The usual folders of a mailbox: Inbox "5", Calendar "8", Contacts "9",
// Tasks "7", Notes "10".
std::vector<ServerFolder> MailboxFolders();
std::vector<ServerFolder> InboxOnly();

#endif /* TESTEASCLIENT_H_ */

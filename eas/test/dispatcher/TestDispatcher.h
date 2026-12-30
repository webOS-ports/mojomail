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


#ifndef TESTDISPATCHER_H_
#define TESTDISPATCHER_H_

#include "EasBusDispatcher.h"
#include "client/TestEasClient.h"
#include "dispatcher/FakeLunaService.h"
#include <glib.h>
#include <map>
#include <string>
#include <unistd.h>

// EasBusDispatcher as the service runs it, but for the two things a test
// cannot have: its clients are TestEasClients (their commands are answered by
// the test, their bus is the FakeBus), and attachments go to a directory of
// the test's.
class TestDispatcher : public EasBusDispatcher
{
public:
	TestDispatcher(FakeLunaService& service, const boost::shared_ptr<DatabaseInterface>& database,
				   FakeBus& bus, const std::string& attachmentRoot);

	// The clients the dispatcher made, by account id as JSON.
	std::map<std::string, MojRefCountedPtr<TestEasClient> > made;
	size_t ClientCount() const { return m_clients.size(); }
	// A createBridgeAccount is waiting for the Accounts service.
	bool CreatePending() const { return m_pendingCreateMsg.get() != NULL; }
	// The directory the service itself writes attachments under.
	std::string ServiceAttachmentRoot() const { return EasBusDispatcher::AttachmentRoot(); }

protected:
	virtual MojRefCountedPtr<EasClient> CreateClient(const MojObject& accountId);
	virtual std::string AttachmentRoot() const { return m_root; }

private:
	FakeBus&	m_bus;
	std::string	m_root;
};

// A dispatcher with its service, database and bus, and the caller's side of
// the bus methods.
class DispatcherFixture
{
public:
	DispatcherFixture();
	~DispatcherFixture();

	// Call a method of the service with a payload (JSON), the way
	// MojService::dispatchRequest() does: an error the handler returns without
	// having replied becomes the reply.
	FakeMessagePtr Call(const std::string& method, const std::string& json);

	// The client the dispatcher made for an account; fails the test when it
	// made none.
	MojRefCountedPtr<TestEasClient> Client(const std::string& accountId = "account-1");
	bool HasClient(const std::string& accountId = "account-1") const;
	// A client past its handshake, idle, with its account on server.
	MojRefCountedPtr<TestEasClient> WarmClient(const std::string& accountId = "account-1",
											   const std::string& server = "https://eas.example.invalid");
	// A warm client in push mode with an inbox, its Ping out and unanswered
	// (pings[0]).
	MojRefCountedPtr<TestEasClient> PushingClient(const std::string& accountId = "account-1");
	// Answer the database and run the main loop until both are quiet.
	void Settle();

	// The record of an account as an earlier run left it. Returns its _id.
	MojObject StoreAccount(const std::string& accountId = "account-1",
						   const std::string& accessToken = "stored-token");
	MojObject StoreFolder(const std::string& accountId, const std::string& serverId,
						  const std::string& name, int type);
	std::vector<MojObject> AccountRows() const;

	// Where downloadAttachment writes in this test; removed with the fixture.
	std::string							root;
	boost::shared_ptr<FakeEasDatabase>	db;
	FakeBus								bus;
	FakeLunaService						service;
	MojRefCountedPtr<TestDispatcher>	dispatcher;
};

// Run the service until condition() holds: for what comes back from a worker
// thread (a transfer to LoopbackServer), which no Settle() can wait for.
// False when it does not hold within the time.
template <class CONDITION>
bool WaitFor(DispatcherFixture& f, CONDITION condition, int seconds = 8)
{
	const gint64 deadline = g_get_monotonic_time() + seconds * G_USEC_PER_SEC;
	for (;;) {
		f.Settle();
		if (condition()) {
			return true;
		}
		if (g_get_monotonic_time() > deadline) {
			return false;
		}
		usleep(5 * 1000);
	}
}

// The whole of a file; "" when it cannot be read.
std::string ReadFile(const std::string& path);

#endif /* TESTDISPATCHER_H_ */

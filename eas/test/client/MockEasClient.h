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

#ifndef MOCKEASCLIENT_H_
#define MOCKEASCLIENT_H_

#include "EasClient.h"
#include <boost/shared_ptr.hpp>
#include <string>

// A test EasClient with no bus, dispatcher or database — constructed exactly as
// MockImapClient constructs ImapClient (NULL service, NULL dispatcher, fake
// account id). Nothing here touches the null pointers: EasCommand's Complete()/
// Failure() path only reaches the client through Command::Listener::CommandComplete.
//
// CommandComplete() is overridden to count the notifications and forward straight
// to the owned CommandManager, so a test can observe the command being released
// from the manager's active list WITHOUT running the real EasClient state machine
// (which would call GetAccountFromDatabase() over the — here null — bus). This
// mirrors how MockImapClient short-circuits ImapClient's bus-driven overrides.
class MockEasClient : public EasClient
{
public:
	MockEasClient();
	// With an account id, a database (FakeEasDatabase in the tests) and the
	// protocol version the server would have negotiated ("16.1", "14.1").
	MockEasClient(const MojObject& accountId,
				  const boost::shared_ptr<DatabaseInterface>& database,
				  const std::string& protocolVersion);
	virtual ~MockEasClient();

	// Make a folder known to the client, as FolderSync or the folder load at
	// start does; SyncComplete() and SyncKeyInvalid() keep its sync key.
	void AddFolder(const EasFolder& folder) { m_folders.push_back(folder); }

	// Command::Listener (via EasClient). Count the call, then release the command
	// from the active list through the manager directly.
	virtual void CommandComplete(Command* command);

	CommandManager& GetCommandManager() { return *m_commandManager; }
	int CompleteCount() const { return m_completeCount; }

private:
	int m_completeCount;
};

#endif /* MOCKEASCLIENT_H_ */

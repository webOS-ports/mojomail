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

#include "client/MockEasClient.h"
#include <boost/shared_ptr.hpp>

class DatabaseInterface;

static MojObject s_fakeAccountId;

MockEasClient::MockEasClient()
: EasClient(NULL, NULL, s_fakeAccountId, boost::shared_ptr<DatabaseInterface>())
, m_completeCount(0)
{
}

MockEasClient::MockEasClient(const MojObject& accountId,
							 const boost::shared_ptr<DatabaseInterface>& database,
							 const std::string& protocolVersion)
: EasClient(NULL, NULL, accountId, database)
, m_completeCount(0)
{
	SetProtocolVersion(protocolVersion);
}

MockEasClient::~MockEasClient()
{
}

void MockEasClient::CommandComplete(Command* command)
{
	m_completeCount++;
	// Release the command from the manager's active list, as the real
	// EasClient::CommandComplete does, but without the state-machine follow-up
	// (CheckQueue -> GetAccountFromDatabase) that needs a live bus/database.
	m_commandManager->CommandComplete(command);
}

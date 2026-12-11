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

// A push connection that dies teaches the session how long the server lets
// IDLE run, unless it timed out: then the way to the server died (the TCP
// keepalive found it gone), and the server's limit is not what ended it.

#include "client/MockImapSession.h"
#include "client/MockImapClient.h"
#include "client/IdleLimitTracker.h"
#include "data/ImapAccount.h"
#include "network/SocketConnection.h"
#include "MockTestSetup.h"
#include <gtest/gtest.h>
#include <ctime>
#include <stdexcept>

namespace {

// A connection with no socket that answers TimedOut as told
class FakeConnection : public SocketConnection
{
public:
	explicit FakeConnection(bool timedOut) : SocketConnection(NULL, false), m_timedOut(timedOut) {}

	bool TimedOut() const override { return m_timedOut; }

	bool m_timedOut;
};

class IdlingSession : public MockImapSession
{
public:
	IdlingSession(const MojRefCountedPtr<MockImapClient>& client, MockDatabase& db)
	: MockImapSession(client, db), m_account(new ImapAccount())
	{
		SetAccount(m_account);
	}

	// The IDLE connection dies after the given seconds. The session is
	// already disconnecting, as when the connection closed under it, so
	// IdleError does not go on to disconnect the fake connection.
	// Without an error (reported), IDLE just ends in that state.
	void IdleConnectionDies(int seconds, bool timedOut, bool reported = true)
	{
		m_connection.reset(new FakeConnection(timedOut));
		m_state = State_Disconnecting;
		m_idleMode = IdleMode_IDLE;
		m_idleStartTime = time(NULL) - seconds;
		m_reconnectRequested = false;

		if(reported) {
			IdleError(std::runtime_error("unexpected end of stream"), false);
		}
		IdleDone();
		m_connection.reset();
	}

	int GetLearnedLimit() const { return m_idleLimit.GetLimit(); }
	bool GetReconnectRequested() const { return m_reconnectRequested; }

	boost::shared_ptr<ImapAccount> m_account;
};

} // namespace

TEST(IdleDropTest, LearnsTheServersLimitFromTwoEarlyDrops)
{
	MockTestSetup setup;
	MojRefCountedPtr<IdlingSession> session(new IdlingSession(setup.GetClientPtr(), setup.GetDatabase()));

	session->IdleConnectionDies(213, false);
	session->IdleConnectionDies(213, false);

	EXPECT_EQ(213, session->GetLearnedLimit());
	EXPECT_TRUE(session->GetReconnectRequested());
}

TEST(IdleDropTest, DoesNotTakeATimeoutForTheServersLimit)
{
	// As on a Q25 that moved from mobile data to wifi: the keepalive (120 s
	// idle, then 3 probes 30 s apart) ended IDLE about 213 s in
	MockTestSetup setup;
	MojRefCountedPtr<IdlingSession> session(new IdlingSession(setup.GetClientPtr(), setup.GetDatabase()));

	session->IdleConnectionDies(213, true);
	session->IdleConnectionDies(213, true);

	EXPECT_EQ(0, session->GetLearnedLimit());
	EXPECT_FALSE(session->GetReconnectRequested());
}

TEST(IdleDropTest, ATimeoutInBetweenLeavesTheDropsAroundIt)
{
	MockTestSetup setup;
	MojRefCountedPtr<IdlingSession> session(new IdlingSession(setup.GetClientPtr(), setup.GetDatabase()));

	session->IdleConnectionDies(30, false);
	session->IdleConnectionDies(213, true);
	session->IdleConnectionDies(31, false);

	EXPECT_EQ(30, session->GetLearnedLimit());
}

TEST(IdleDropTest, ATimeoutIsForgottenOnceThatConnectionIsDone)
{
	// IDLE can also end without an error from the command; a timeout before
	// that must not make the session overlook the drops after it
	MockTestSetup setup;
	MojRefCountedPtr<IdlingSession> session(new IdlingSession(setup.GetClientPtr(), setup.GetDatabase()));

	session->IdleConnectionDies(213, true);
	session->IdleConnectionDies(30, false, false);
	session->IdleConnectionDies(30, false, false);

	EXPECT_EQ(30, session->GetLearnedLimit());
}

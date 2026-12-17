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

// What the server's answer to LOGIN makes of the account: only a refusal of
// the password may be reported as a bad password, which stops the account
// from syncing until a login succeeds.

#include "client/MockImapSession.h"
#include "client/MockImapClient.h"
#include "commands/LoginCommand.h"
#include "data/ImapLoginSettings.h"
#include "MockTestSetup.h"
#include <gtest/gtest.h>
#include <string>

namespace {

// A session that notes how the login went instead of acting on it
class LoggingInSession : public MockImapSession
{
public:
	LoggingInSession(const MojRefCountedPtr<MockImapClient>& client, MockDatabase& db)
	: MockImapSession(client, db), m_succeeded(false), m_failures(0), m_error(MailError::NONE), m_stored(false)
	{
		m_settings.SetUsername("user");
		m_settings.SetPassword("secret");
	}

	const ImapLoginSettings& GetLoginSettings() override { return m_settings; }

	void LoginSuccess() override { m_succeeded = true; }

	void LoginFailure(MailError::ErrorCode errorCode, const std::string& serverMessage) override
	{
		m_failures++;
		m_error = errorCode;
		m_message = serverMessage;
		m_stored = ShouldReportError(errorCode);
	}

	ImapLoginSettings		m_settings;
	bool					m_succeeded;
	int						m_failures;
	MailError::ErrorCode	m_error;
	std::string				m_message;
	bool					m_stored;	// whether the error is kept on the account
};

class LoginCommandTest : public testing::Test
{
protected:
	LoginCommandTest()
	: m_session(new LoggingInSession(m_setup.GetClientPtr(), m_setup.GetDatabase()))
	{
		m_session->SetBusClient(m_setup.GetClient());
	}

	// Log in, with the server answering "<tag> <response>"
	void Login(const std::string& response)
	{
		MojRefCountedPtr<LoginCommand> command(new LoginCommand(*m_session));
		command->Run();

		ASSERT_EQ("A1 LOGIN \"user\" \"secret\"", m_session->GetMockOutputStream()->GetLine());
		m_session->GetMockInputStream()->FeedLine("A1 " + response);
	}

	void ExpectFailure(const std::string& message, MailError::ErrorCode errorCode, bool stored)
	{
		Login("NO " + message);

		EXPECT_FALSE(m_session->m_succeeded);
		EXPECT_EQ(1, m_session->m_failures);
		EXPECT_EQ(errorCode, m_session->m_error);
		EXPECT_EQ(message, m_session->m_message);
		EXPECT_EQ(stored, m_session->m_stored);
	}

	MockTestSetup						m_setup;
	MojRefCountedPtr<LoggingInSession>	m_session;
};

} // namespace

TEST_F(LoginCommandTest, Success)
{
	Login("OK LOGIN Ok.");

	EXPECT_TRUE(m_session->m_succeeded);
	EXPECT_EQ(0, m_session->m_failures);
}

TEST_F(LoginCommandTest, UnavailableIsNotABadPassword)
{
	// imap.transip.email, 17 December 2026; the same password worked before
	// and after
	ExpectFailure("[UNAVAILABLE] Account is temporarily unavailable.", MailError::ACCOUNT_UNAVAILABLE, false);
}

TEST_F(LoginCommandTest, InUseIsNotABadPassword)
{
	ExpectFailure("[INUSE] Mailbox in use", MailError::ACCOUNT_UNAVAILABLE, false);
}

TEST_F(LoginCommandTest, LimitIsNotABadPassword)
{
	ExpectFailure("[LIMIT] Too many connections", MailError::ACCOUNT_UNAVAILABLE, false);
}

TEST_F(LoginCommandTest, ServerBugIsNotABadPassword)
{
	ExpectFailure("[SERVERBUG] This should not happen", MailError::SERVER_ERROR, false);
}

TEST_F(LoginCommandTest, ResponseCodeInAnyCase)
{
	ExpectFailure("[unavailable] try again later", MailError::ACCOUNT_UNAVAILABLE, false);
}

TEST_F(LoginCommandTest, AuthenticationFailedIsABadPassword)
{
	ExpectFailure("[AUTHENTICATIONFAILED] Authentication failed.", MailError::BAD_USERNAME_OR_PASSWORD, true);
}

TEST_F(LoginCommandTest, NoResponseCodeIsABadPassword)
{
	ExpectFailure("LOGIN failed", MailError::BAD_USERNAME_OR_PASSWORD, true);
}

TEST_F(LoginCommandTest, OnlyALeadingResponseCodeCounts)
{
	ExpectFailure("Login failed, not [UNAVAILABLE]", MailError::BAD_USERNAME_OR_PASSWORD, true);
}

TEST_F(LoginCommandTest, GmailTooManyConnections)
{
	ExpectFailure("[ALERT] Too many simultaneous connections. (Failure)", MailError::ACCOUNT_UNAVAILABLE, false);
}

TEST_F(LoginCommandTest, GmailWebLoginRequired)
{
	ExpectFailure("[ALERT] Web login required (Failure)", MailError::ACCOUNT_WEB_LOGIN_REQUIRED, true);
}

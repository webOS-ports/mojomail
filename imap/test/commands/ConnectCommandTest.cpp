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

// ConnectCommand gives the connection it makes the keepalive from ImapConfig.

#include "client/MockImapSession.h"
#include "client/MockImapClient.h"
#include "commands/ConnectCommand.h"
#include "data/ImapLoginSettings.h"
#include "ImapConfig.h"
#include "MockTestSetup.h"
#include "core/MojObject.h"
#include <gtest/gtest.h>
#include <glib.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

// A session that connects to 127.0.0.1:port and keeps the connection,
// instead of going on to log in
class ConnectingSession : public MockImapSession
{
public:
	ConnectingSession(const MojRefCountedPtr<MockImapClient>& client, MockDatabase& db, int port)
	: MockImapSession(client, db), m_done(false), m_failed(false)
	{
		m_settings.SetHostname("127.0.0.1");
		m_settings.SetPort(port);
		m_settings.SetEncryption(ImapLoginSettings::Encrypt_None);
	}

	const ImapLoginSettings& GetLoginSettings() override { return m_settings; }

	void Connected(const MojRefCountedPtr<SocketConnection>& connection) override
	{
		m_made = connection;
		m_done = true;
	}

	void ConnectFailure(const std::exception&) override
	{
		m_failed = true;
		m_done = true;
	}

	ImapLoginSettings					m_settings;
	MojRefCountedPtr<SocketConnection>	m_made;
	bool								m_done;
	bool								m_failed;
};

// Sets the keepalive in the global ImapConfig for one test
class KeepAliveConfig
{
public:
	KeepAliveConfig(int idle, int interval, int count)
	: m_config(ImapConfig::GetConfig()),
	  m_idle(m_config.GetSocketKeepAliveIdle()),
	  m_interval(m_config.GetSocketKeepAliveInterval()),
	  m_count(m_config.GetSocketKeepAliveCount())
	{
		m_config.SetSocketKeepAliveIdle(idle);
		m_config.SetSocketKeepAliveInterval(interval);
		m_config.SetSocketKeepAliveCount(count);
	}

	~KeepAliveConfig()
	{
		m_config.SetSocketKeepAliveIdle(m_idle);
		m_config.SetSocketKeepAliveInterval(m_interval);
		m_config.SetSocketKeepAliveCount(m_count);
	}

	ImapConfig& m_config;
	int m_idle, m_interval, m_count;
};

int GetIntOption(int fd, int level, int name)
{
	int value = -1;
	socklen_t len = sizeof(value);
	return getsockopt(fd, level, name, &value, &len) == 0 ? value : -1;
}

} // namespace

TEST(ConnectCommandTest, ConnectsWithTheConfiguredKeepAlive)
{
	int listenFd = socket(AF_INET, SOCK_STREAM, 0);
	ASSERT_GE(listenFd, 0);
	struct sockaddr_in sa = {};
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	socklen_t len = sizeof(sa);
	ASSERT_EQ(0, bind(listenFd, reinterpret_cast<struct sockaddr*>(&sa), sizeof(sa)));
	ASSERT_EQ(0, listen(listenFd, 1));
	ASSERT_EQ(0, getsockname(listenFd, reinterpret_cast<struct sockaddr*>(&sa), &len));

	KeepAliveConfig config(77, 11, 4);

	MockTestSetup setup;
	MojRefCountedPtr<ConnectingSession> session(new ConnectingSession(setup.GetClientPtr(), setup.GetDatabase(), ntohs(sa.sin_port)));
	session->SetBusClient(setup.GetClient());

	MojRefCountedPtr<ConnectCommand> command(new ConnectCommand(*session));
	command->Run();

	gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
	while(!session->m_done && g_get_monotonic_time() < deadline) {
		if(!g_main_context_iteration(NULL, FALSE)) {
			g_usleep(1000);
		}
	}
	ASSERT_TRUE(session->m_done) << "connect did not complete";
	ASSERT_FALSE(session->m_failed) << "connect failed";
	ASSERT_TRUE(session->m_made.get());

	MojObject status;
	session->m_made->Status(status);
	bool found = false;
	int fd = -1;
	ASSERT_EQ(MojErrNone, status.get("channelFd", fd, found));
	ASSERT_TRUE(found);
	ASSERT_GE(fd, 0);

	EXPECT_EQ(1, GetIntOption(fd, SOL_SOCKET, SO_KEEPALIVE));
	EXPECT_EQ(77, GetIntOption(fd, IPPROTO_TCP, TCP_KEEPIDLE));
	EXPECT_EQ(11, GetIntOption(fd, IPPROTO_TCP, TCP_KEEPINTVL));
	EXPECT_EQ(4, GetIntOption(fd, IPPROTO_TCP, TCP_KEEPCNT));

	session->m_made->Shutdown();
	close(listenFd);
}

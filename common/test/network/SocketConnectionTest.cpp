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

// SocketConnection over real TCP to a listener on 127.0.0.1: its socket, and
// the keepalive it turns on once connected.

#include "network/SocketConnection.h"
#include "core/MojObject.h"
#include "core/MojSignal.h"
#include <gtest/gtest.h>
#include <glib.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#include <exception>

namespace {

class ConnectWaiter : public MojSignalHandler
{
public:
	ConnectWaiter() : m_slot(this, &ConnectWaiter::Connected), m_done(false), m_failed(false) {}

	MojErr Connected(const std::exception* exc)
	{
		m_done = true;
		m_failed = (exc != NULL);
		return MojErrNone;
	}

	SocketConnection::ConnectedSignal::Slot<ConnectWaiter> m_slot;
	bool m_done;
	bool m_failed;
};

// A listening socket on 127.0.0.1; the kernel completes connections to it
// without an accept()
class Listener
{
public:
	Listener() : m_fd(socket(AF_INET, SOCK_STREAM, 0)), m_port(0)
	{
		struct sockaddr_in sa = {};
		sa.sin_family = AF_INET;
		sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		socklen_t len = sizeof(sa);
		if(m_fd >= 0 && bind(m_fd, reinterpret_cast<struct sockaddr*>(&sa), sizeof(sa)) == 0
				&& listen(m_fd, 4) == 0
				&& getsockname(m_fd, reinterpret_cast<struct sockaddr*>(&sa), &len) == 0) {
			m_port = ntohs(sa.sin_port);
		}
	}

	~Listener()
	{
		if(m_fd >= 0) {
			close(m_fd);
		}
	}

	int m_fd;
	int m_port;
};

// The descriptor as SocketConnection reports it, or -2 if it reports none
int ChannelFd(const SocketConnection& connection)
{
	MojObject status;
	connection.Status(status);

	bool found = false;
	int fd = -2;
	MojErr err = status.get("channelFd", fd, found);
	return (err == MojErrNone && found) ? fd : -2;
}

int GetIntOption(int fd, int level, int name)
{
	int value = -1;
	socklen_t len = sizeof(value);
	return getsockopt(fd, level, name, &value, &len) == 0 ? value : -1;
}

// Connects, running the default main context (palmsocket's) until done
void ConnectAndWait(SocketConnection& connection, ConnectWaiter& waiter)
{
	connection.Connect(waiter.m_slot);

	gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
	while(!waiter.m_done && g_get_monotonic_time() < deadline) {
		if(!g_main_context_iteration(NULL, FALSE)) {
			g_usleep(1000);
		}
	}
	ASSERT_TRUE(waiter.m_done) << "connect did not complete";
	ASSERT_FALSE(waiter.m_failed) << "connect failed";
}

} // namespace

TEST(SocketConnectionTest, ReportsItsOwnSocket)
{
	Listener listener;
	ASSERT_GT(listener.m_port, 0);

	MojRefCountedPtr<SocketConnection> connection = SocketConnection::CreateSocket("127.0.0.1", listener.m_port, false);
	ASSERT_TRUE(connection.get());

	// No socket yet: it is created when connecting
	EXPECT_EQ(-1, ChannelFd(*connection));

	MojRefCountedPtr<ConnectWaiter> waiter(new ConnectWaiter);
	ConnectAndWait(*connection, *waiter);

	int fd = ChannelFd(*connection);
	ASSERT_GE(fd, 0);

	struct sockaddr_in peer = {};
	socklen_t len = sizeof(peer);
	ASSERT_EQ(0, getpeername(fd, reinterpret_cast<struct sockaddr*>(&peer), &len));
	EXPECT_EQ(listener.m_port, ntohs(peer.sin_port));
	EXPECT_EQ(htonl(INADDR_LOOPBACK), peer.sin_addr.s_addr);

	connection->Shutdown();
}

TEST(SocketConnectionTest, TurnsOnKeepAliveOnceConnected)
{
	Listener listener;
	ASSERT_GT(listener.m_port, 0);

	MojRefCountedPtr<SocketConnection> connection = SocketConnection::CreateSocket("127.0.0.1", listener.m_port, false);
	ASSERT_TRUE(connection.get());
	connection->SetKeepAlive(120, 30, 3);

	MojRefCountedPtr<ConnectWaiter> waiter(new ConnectWaiter);
	ConnectAndWait(*connection, *waiter);

	int fd = ChannelFd(*connection);
	ASSERT_GE(fd, 0);
	EXPECT_EQ(1, GetIntOption(fd, SOL_SOCKET, SO_KEEPALIVE));
	EXPECT_EQ(120, GetIntOption(fd, IPPROTO_TCP, TCP_KEEPIDLE));
	EXPECT_EQ(30, GetIntOption(fd, IPPROTO_TCP, TCP_KEEPINTVL));
	EXPECT_EQ(3, GetIntOption(fd, IPPROTO_TCP, TCP_KEEPCNT));

	connection->Shutdown();
}

TEST(SocketConnectionTest, LeavesKeepAliveOffUnlessAsked)
{
	Listener listener;
	ASSERT_GT(listener.m_port, 0);

	MojRefCountedPtr<SocketConnection> connection = SocketConnection::CreateSocket("127.0.0.1", listener.m_port, false);
	ASSERT_TRUE(connection.get());
	connection->SetKeepAlive(0, 30, 3);

	MojRefCountedPtr<ConnectWaiter> waiter(new ConnectWaiter);
	ConnectAndWait(*connection, *waiter);

	int fd = ChannelFd(*connection);
	ASSERT_GE(fd, 0);
	EXPECT_EQ(0, GetIntOption(fd, SOL_SOCKET, SO_KEEPALIVE));

	connection->Shutdown();
}

TEST(SocketConnectionTest, ACloseByThePeerIsNotATimeout)
{
	// A server that drops the connection resets or closes it; only a keepalive
	// or retransmission that gets no answer at all times out (ETIMEDOUT).
	Listener listener;
	ASSERT_GT(listener.m_port, 0);

	MojRefCountedPtr<SocketConnection> connection = SocketConnection::CreateSocket("127.0.0.1", listener.m_port, false);
	ASSERT_TRUE(connection.get());

	MojRefCountedPtr<ConnectWaiter> waiter(new ConnectWaiter);
	ConnectAndWait(*connection, *waiter);
	EXPECT_FALSE(connection->TimedOut());

	// The server's end resets the connection
	int server = accept(listener.m_fd, NULL, NULL);
	ASSERT_GE(server, 0);
	struct linger reset = {1, 0};
	ASSERT_EQ(0, setsockopt(server, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)));
	close(server);

	bool failed = false;
	gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
	while(!failed && g_get_monotonic_time() < deadline) {
		char buf[16];
		bool eof = false;
		try {
			connection->Read(buf, sizeof(buf), eof);
		} catch(const std::exception&) {
			failed = true;
		}
		if(eof) {
			failed = true;
		} else if(!g_main_context_iteration(NULL, FALSE)) {
			g_usleep(1000);
		}
	}
	ASSERT_TRUE(failed) << "the read did not see the reset";
	EXPECT_FALSE(connection->TimedOut());

	connection->Shutdown();
}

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


#include "dispatcher/LoopbackServer.h"
#include <arpa/inet.h>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace {

int ListenOnLoopback(int& portOut)
{
	const int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) {
		return -1;
	}
	struct sockaddr_in addr = sockaddr_in();
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = 0;
	socklen_t len = sizeof(addr);
	if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0
		|| listen(fd, 8) != 0
		|| getsockname(fd, reinterpret_cast<struct sockaddr*>(&addr), &len) != 0) {
		close(fd);
		return -1;
	}
	portOut = ntohs(addr.sin_port);
	return fd;
}

std::string UrlOf(int port)
{
	char buf[64];
	snprintf(buf, sizeof(buf), "http://127.0.0.1:%d", port);
	return buf;
}

std::string Lower(std::string s)
{
	for (size_t i = 0; i < s.size(); ++i) {
		s[i] = static_cast<char>(tolower(static_cast<unsigned char>(s[i])));
	}
	return s;
}

void WriteAll(int fd, const std::string& data)
{
	size_t done = 0;
	while (done < data.size()) {
		const ssize_t n = send(fd, data.data() + done, data.size() - done, MSG_NOSIGNAL);
		if (n <= 0) {
			return;
		}
		done += static_cast<size_t>(n);
	}
}

} // namespace

LoopbackServer::LoopbackServer()
: m_listen(-1),
  m_port(0),
  m_nextAnswer(0),
  m_hungUp(0),
  m_released(0),
  m_stop(false)
{
	// curl must not hand 127.0.0.1 to a proxy the build host has configured.
	setenv("no_proxy", "127.0.0.1", 1);
	setenv("NO_PROXY", "127.0.0.1", 1);
	m_listen = ListenOnLoopback(m_port);
	EXPECT_GE(m_listen, 0) << "cannot listen on 127.0.0.1";
	if (m_listen >= 0) {
		m_thread = std::thread(&LoopbackServer::Serve, this);
	}
}

LoopbackServer::~LoopbackServer()
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_stop = true;
	}
	m_releasedOrStopped.notify_all();
	if (m_listen >= 0) {
		// Wakes the accept() the thread sits in.
		shutdown(m_listen, SHUT_RDWR);
	}
	if (m_thread.joinable()) {
		m_thread.join();
	}
	if (m_listen >= 0) {
		close(m_listen);
	}
}

std::string LoopbackServer::Url() const
{
	return UrlOf(m_port);
}

std::string LoopbackServer::ClosedUrl()
{
	int port = 0;
	const int fd = ListenOnLoopback(port);
	EXPECT_GE(fd, 0) << "cannot bind on 127.0.0.1";
	if (fd >= 0) {
		close(fd);
	}
	return UrlOf(port);
}

void LoopbackServer::Answer(int status, const std::string& headers, const std::string& body)
{
	Canned canned;
	canned.status = status;
	canned.headers = headers;
	canned.body = body;
	canned.hold = false;
	canned.gated = false;
	std::lock_guard<std::mutex> lock(m_mutex);
	m_answers.push_back(canned);
}

void LoopbackServer::AnswerOnRelease(int status, const std::string& headers, const std::string& body)
{
	Canned canned;
	canned.status = status;
	canned.headers = headers;
	canned.body = body;
	canned.hold = false;
	canned.gated = true;
	std::lock_guard<std::mutex> lock(m_mutex);
	m_answers.push_back(canned);
}

void LoopbackServer::Release()
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		++m_released;
	}
	m_releasedOrStopped.notify_all();
}

void LoopbackServer::Hold()
{
	Canned canned;
	canned.status = 0;
	canned.hold = true;
	canned.gated = false;
	std::lock_guard<std::mutex> lock(m_mutex);
	m_answers.push_back(canned);
}

size_t LoopbackServer::HungUp()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_hungUp;
}

std::vector<LoopbackServer::Request> LoopbackServer::Requests()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_requests;
}

void LoopbackServer::Serve()
{
	for (;;) {
		const int fd = accept(m_listen, NULL, NULL);
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_stop) {
				if (fd >= 0) {
					close(fd);
				}
				return;
			}
		}
		if (fd < 0) {
			return;
		}
		Handle(fd);
		close(fd);
	}
}

void LoopbackServer::Handle(int fd)
{
	// A client that stops talking must not hold the test up for ever.
	struct timeval timeout;
	timeout.tv_sec = 10;
	timeout.tv_usec = 0;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

	std::string data;
	size_t headEnd = std::string::npos;
	size_t bodyLength = 0;
	char buf[4096];
	for (;;) {
		if (headEnd == std::string::npos) {
			headEnd = data.find("\r\n\r\n");
			if (headEnd != std::string::npos) {
				const std::string head = Lower(data.substr(0, headEnd));
				const size_t at = head.find("\r\ncontent-length:");
				if (at != std::string::npos) {
					bodyLength = static_cast<size_t>(strtoul(head.c_str() + at + 17, NULL, 10));
				}
			}
		}
		if (headEnd != std::string::npos && data.size() >= headEnd + 4 + bodyLength) {
			break;
		}
		const ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n <= 0) {
			return;
		}
		data.append(buf, static_cast<size_t>(n));
	}

	Request request;
	const std::string head = data.substr(0, headEnd);
	const size_t lineEnd = head.find("\r\n");
	const std::string first = head.substr(0, lineEnd);
	const size_t sp1 = first.find(' ');
	const size_t sp2 = first.rfind(' ');
	if (sp1 != std::string::npos && sp2 > sp1) {
		request.method = first.substr(0, sp1);
		request.target = first.substr(sp1 + 1, sp2 - sp1 - 1);
	}
	size_t pos = lineEnd;
	while (pos != std::string::npos && pos + 2 < head.size()) {
		const size_t next = head.find("\r\n", pos + 2);
		const std::string line = head.substr(pos + 2, next == std::string::npos ? std::string::npos : next - pos - 2);
		const size_t colon = line.find(':');
		if (colon != std::string::npos) {
			size_t value = colon + 1;
			while (value < line.size() && line[value] == ' ') {
				++value;
			}
			request.headers[Lower(line.substr(0, colon))] = line.substr(value);
		}
		pos = next;
	}
	request.body = data.substr(headEnd + 4, bodyLength);

	Canned canned;
	canned.status = 500;
	canned.hold = false;
	canned.gated = false;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_requests.push_back(request);
		if (m_nextAnswer < m_answers.size()) {
			canned = m_answers[m_nextAnswer++];
		}
	}
	if (canned.hold) {
		// Say nothing. recv() returns 0 when the client closes its side, and
		// fails when the ten seconds of SO_RCVTIMEO are over.
		for (;;) {
			const ssize_t n = recv(fd, buf, sizeof(buf), 0);
			if (n == 0) {
				std::lock_guard<std::mutex> lock(m_mutex);
				++m_hungUp;
			}
			if (n <= 0) {
				return;
			}
		}
	}
	if (canned.gated) {
		// Until the test lets it go, or ends.
		std::unique_lock<std::mutex> lock(m_mutex);
		while (m_released == 0 && !m_stop) {
			m_releasedOrStopped.wait(lock);
		}
		if (m_released == 0) {
			return;
		}
		--m_released;
	}
	char status[96];
	snprintf(status, sizeof(status), "HTTP/1.1 %d Test\r\nContent-Length: %lu\r\nConnection: close\r\n",
			 canned.status, static_cast<unsigned long>(canned.body.size()));
	WriteAll(fd, std::string(status) + canned.headers + "\r\n" + canned.body);
}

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


#ifndef LOOPBACKSERVER_H_
#define LOOPBACKSERVER_H_

#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// An HTTP server on 127.0.0.1 inside the test, for the one place of the
// dispatcher that runs curl on the calling thread (the validateAccount probe)
// and for the transfers a command runs on a worker thread (a Ping, the
// ranges of an attachment). It gives the answers the test queued, one for each connection, and
// keeps what it was asked. Nothing leaves the machine.
class LoopbackServer
{
public:
	struct Request
	{
		std::string							method;
		std::string							target;		// path and query
		std::map<std::string, std::string>	headers;	// names in lower case
		std::string							body;

		// A header by its name in lower case; "" when it was not sent.
		std::string Header(const std::string& name) const
		{
			const std::map<std::string, std::string>::const_iterator it = headers.find(name);
			return it == headers.end() ? std::string() : it->second;
		}
	};

	LoopbackServer();
	~LoopbackServer();

	// "http://127.0.0.1:<port>"
	std::string Url() const;
	// The answer to the next request not answered yet: status, extra header
	// lines ("Name: value\r\n" each) and body. With none queued it is a 500.
	void Answer(int status, const std::string& headers = std::string(),
				const std::string& body = std::string());
	// The next request not answered yet gets no answer: the connection is
	// held, as a server holds a Ping, until the client hangs up (or, so that
	// a test cannot hang, for ten seconds).
	void Hold();
	// As Answer(), but the answer is kept back until Release(): the request
	// is there (Requests()) and its transfer is still on its way. One
	// Release() lets one such answer go.
	void AnswerOnRelease(int status, const std::string& headers = std::string(),
						 const std::string& body = std::string());
	void Release();
	std::vector<Request> Requests();
	// The held connections the client closed.
	size_t HungUp();

	// The URL of a port on 127.0.0.1 nothing listens on.
	static std::string ClosedUrl();

private:
	struct Canned
	{
		int			status;
		std::string	headers;
		std::string	body;
		bool		hold;
		bool		gated;
	};

	void Serve();
	void Handle(int fd);

	int					m_listen;
	int					m_port;
	std::mutex			m_mutex;
	std::vector<Canned>	m_answers;
	size_t				m_nextAnswer;
	std::vector<Request> m_requests;
	size_t				m_hungUp;
	size_t				m_released;
	std::condition_variable m_releasedOrStopped;
	bool				m_stop;
	std::thread			m_thread;
};

#endif /* LOOPBACKSERVER_H_ */

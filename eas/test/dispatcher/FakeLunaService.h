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


#ifndef FAKELUNASERVICE_H_
#define FAKELUNASERVICE_H_

#include "core/MojObject.h"
#include "core/MojObjectBuilder.h"
#include "core/MojServiceMessage.h"
#include "core/MojServiceRequest.h"
#include "luna/MojLunaService.h"
#include <string>
#include <vector>

// A request of a bus method that stays in the test: it keeps every reply.
class FakeMessage : public MojServiceMessage
{
public:
	FakeMessage(MojService* service, const std::string& method);

	virtual MojObjectVisitor& writer() { return m_builder; }
	virtual const MojChar* queue() const { return NULL; }
	virtual const MojChar* appId() const { return "com.palm.app.email"; }
	virtual const MojChar* category() const { return "/"; }
	virtual const MojChar* method() const { return m_method.c_str(); }
	virtual const MojChar* senderAddress() const { return "test"; }
	virtual const MojChar* senderId() const { return "test"; }
	virtual const MojChar* senderExePath() const { return ""; }
	virtual const MojChar* senderTrustLevel() const { return ""; }
	virtual MojErr payload(MojObjectVisitor&) const { return MojErrNone; }
	virtual MojErr payload(MojObject& objOut) const { objOut = MojObject(); return MojErrNone; }
	virtual Token token() const { return 1; }
	virtual bool hasData() const { return false; }

	const std::vector<MojObject>& Replies() const { return m_replies; }
	size_t Count() const { return m_replies.size(); }
	// The newest reply; fails the test when there is none.
	MojObject Last() const;
	// Of the newest reply: returnValue is there and true / false.
	bool Ok() const;
	bool Failed() const;
	MojInt64 ErrorCode() const;
	// errorText, or errorCode where that is the string (the OAuth methods).
	std::string ErrorText() const;

	// What the handler returned.
	MojErr	handlerErr;

protected:
	virtual MojErr replyImpl();

private:
	std::string				m_method;
	MojObjectBuilder		m_builder;
	std::vector<MojObject>	m_replies;
};

typedef MojRefCountedPtr<FakeMessage> FakeMessagePtr;

// The MojLunaService of a dispatcher under test, with no bus behind it: a
// request made with createRequest() and sent is kept, and the test answers it.
class FakeLunaService : public MojLunaService
{
public:
	struct Sent
	{
		Sent() : answered(false), cancelled(false) {}

		std::string							service;
		std::string							method;
		MojObject							payload;
		MojRefCountedPtr<MojServiceRequest>	request;
		bool								answered;
		bool								cancelled;
	};

	FakeLunaService();
	virtual ~FakeLunaService();

	using MojLunaService::createRequest;
	virtual MojErr createRequest(MojRefCountedPtr<MojServiceRequest>& reqOut);

	const std::vector<Sent>& Requests() const { return m_sent; }
	size_t Count(const std::string& method) const;
	// The n-th (0-based) request of method; fails the test when there is none.
	Sent Request(const std::string& method, size_t n = 0) const;
	// Answer it the way MojService::dispatchReply() does: a response with
	// returnValue false reaches the caller with its errorCode as the error.
	void Reply(const std::string& method, size_t n, const char* json);
	// Requests still waiting for an answer.
	size_t Waiting() const;
	// The bus goes away: every request still waiting fails.
	void FailWaiting();

	// A createRequest() / a send fails, as when the bus is not there: the
	// next one, or the one after `after` that work.
	void FailNextCreate() { FailNextCreateAfter(0); }
	void FailNextSend() { FailNextSendAfter(0); }
	void FailNextCreateAfter(int after) { m_failCreate = after; }
	void FailNextSendAfter(int after) { m_failSend = after; }

private:
	virtual MojErr sendImpl(MojServiceRequest* req, const MojChar* service, const MojChar* method,
							Token& tokenOut);
	virtual MojErr cancelImpl(MojServiceRequest* req);
	virtual MojErr enableSubscriptionImpl(MojServiceMessage*) { return MojErrNone; }
	virtual MojErr removeSubscriptionImpl(MojServiceMessage*) { return MojErrNone; }

	void Answer(size_t index, const char* json);

	std::vector<Sent>	m_sent;
	Token				m_lastToken;
	int					m_failCreate;	// calls that still work before one fails; -1: none fails
	int					m_failSend;
};

#endif /* FAKELUNASERVICE_H_ */

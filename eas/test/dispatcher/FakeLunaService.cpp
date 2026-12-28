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


#include "dispatcher/FakeLunaService.h"
#include "client/FakeBus.h"
#include "luna/MojLunaRequest.h"
#include <gtest/gtest.h>

FakeMessage::FakeMessage(MojService* service, const std::string& method)
: MojServiceMessage(service, NULL),
  handlerErr(MojErrNone),
  m_method(method)
{
}

MojErr FakeMessage::replyImpl()
{
	m_replies.push_back(m_builder.object());
	return MojErrNone;
}

MojObject FakeMessage::Last() const
{
	if (m_replies.empty()) {
		ADD_FAILURE() << m_method << " was not answered";
		return MojObject();
	}
	return m_replies.back();
}

bool FakeMessage::Ok() const
{
	bool value = false;
	return !m_replies.empty() && m_replies.back().get("returnValue", value) && value;
}

bool FakeMessage::Failed() const
{
	bool value = true;
	return !m_replies.empty() && m_replies.back().get("returnValue", value) && !value;
}

MojInt64 FakeMessage::ErrorCode() const
{
	MojObject code;
	if (m_replies.empty() || !m_replies.back().get("errorCode", code) || code.type() != MojObject::TypeInt) {
		return 0;
	}
	return code.intValue();
}

std::string FakeMessage::ErrorText() const
{
	if (m_replies.empty()) {
		return std::string();
	}
	const std::string text = StrOf(m_replies.back(), "errorText");
	return text.empty() ? StrOf(m_replies.back(), "errorCode") : text;
}

FakeLunaService::FakeLunaService()
: m_lastToken(0),
  m_failCreate(-1),
  m_failSend(-1)
{
}

FakeLunaService::~FakeLunaService()
{
}

MojErr FakeLunaService::createRequest(MojRefCountedPtr<MojServiceRequest>& reqOut)
{
	if (m_failCreate >= 0 && m_failCreate-- == 0) {
		return MojErrNoMem;
	}
	return MojLunaService::createRequest(reqOut);
}

MojErr FakeLunaService::sendImpl(MojServiceRequest* req, const MojChar* service, const MojChar* method,
								 Token& tokenOut)
{
	if (m_failSend >= 0 && m_failSend-- == 0) {
		return MojErrInternal;
	}
	tokenOut = ++m_lastToken;

	Sent sent;
	sent.service = service;
	sent.method = method;
	// Every request comes from MojLunaService::createRequest(). The payload
	// is taken now: MojServiceRequest::send() resets the writer afterwards.
	sent.payload = FromJson(static_cast<MojLunaRequest*>(req)->payload());
	sent.request.reset(req);
	m_sent.push_back(sent);
	return MojErrNone;
}

// The caller let go of a request (its slot was cancelled or destroyed).
MojErr FakeLunaService::cancelImpl(MojServiceRequest* req)
{
	for (size_t i = 0; i < m_sent.size(); ++i) {
		if (m_sent[i].request.get() == req && !m_sent[i].answered) {
			m_sent[i].cancelled = true;
		}
	}
	return MojErrNone;
}

size_t FakeLunaService::Count(const std::string& method) const
{
	size_t count = 0;
	for (size_t i = 0; i < m_sent.size(); ++i) {
		count += m_sent[i].method == method ? 1 : 0;
	}
	return count;
}

FakeLunaService::Sent FakeLunaService::Request(const std::string& method, size_t n) const
{
	size_t seen = 0;
	for (size_t i = 0; i < m_sent.size(); ++i) {
		if (m_sent[i].method == method && seen++ == n) {
			return m_sent[i];
		}
	}
	ADD_FAILURE() << "there is no request " << n << " of " << method;
	return Sent();
}

void FakeLunaService::Reply(const std::string& method, size_t n, const char* json)
{
	size_t seen = 0;
	for (size_t i = 0; i < m_sent.size(); ++i) {
		if (m_sent[i].method == method && seen++ == n) {
			ASSERT_FALSE(m_sent[i].answered) << method << " was answered already";
			ASSERT_FALSE(m_sent[i].cancelled) << "the caller let go of " << method;
			Answer(i, json);
			return;
		}
	}
	FAIL() << "there is no request " << n << " of " << method;
}

void FakeLunaService::Answer(size_t index, const char* json)
{
	// The handler may send the next request, which moves m_sent.
	MojRefCountedPtr<MojServiceRequest> request = m_sent[index].request;
	m_sent[index].answered = true;

	MojObject payload = FromJson(json);
	MojInt64 errCode = MojErrNone;
	bool returnValue = false;
	if (payload.get(MojServiceMessage::ReturnValueKey, returnValue) && !returnValue) {
		if (!payload.get(MojServiceMessage::ErrorCodeKey, errCode)) {
			errCode = MojErrUnknown;
		}
	}
	(void) request->dispatchReply(NULL, payload, static_cast<MojErr>(errCode));
	// As MojLunaService::dispatchReplyImpl() does for a request with one
	// reply: the service lets go of it, which ends it and frees the caller's
	// slot for the next request.
	bool found = false;
	(void) removeRequest(request.get(), found);
	m_sent[index].request.reset();
}

size_t FakeLunaService::Waiting() const
{
	size_t waiting = 0;
	for (size_t i = 0; i < m_sent.size(); ++i) {
		waiting += (!m_sent[i].answered && !m_sent[i].cancelled) ? 1 : 0;
	}
	return waiting;
}

void FakeLunaService::FailWaiting()
{
	// By index: an answer can make the caller send again.
	for (size_t i = 0; i < m_sent.size(); ++i) {
		if (!m_sent[i].answered && !m_sent[i].cancelled) {
			Answer(i, "{\"returnValue\":false,\"errorCode\":-1,\"errorText\":\"the bus is gone\"}");
		}
	}
}

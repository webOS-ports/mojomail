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

#include "data/RecordingDbService.h"
#include <gtest/gtest.h>

class RecordingDbService::Request : public MojServiceRequest
{
public:
	explicit Request(MojService* service) : MojServiceRequest(service) {}
	virtual MojObjectVisitor& writer() { return m_builder; }

	MojObjectBuilder m_builder;
};

RecordingDbService::RecordingDbService()
: m_lastToken(0)
{
}

RecordingDbService::~RecordingDbService()
{
}

MojErr RecordingDbService::createRequest(MojRefCountedPtr<MojServiceRequest>& reqOut)
{
	reqOut.reset(new Request(this));
	return MojErrNone;
}

MojErr RecordingDbService::sendImpl(MojServiceRequest* req, const MojChar* service,
									const MojChar* method, Token& tokenOut)
{
	tokenOut = ++m_lastToken;

	Sent sent;
	sent.service = service;
	sent.method = method;
	// Every request here comes from createRequest() above. The payload is
	// taken now: MojServiceRequest::send() resets the writer afterwards.
	sent.payload = static_cast<Request*>(req)->m_builder.object();
	sent.request.reset(req);
	m_sent.push_back(sent);
	return MojErrNone;
}

const RecordingDbService::Sent& RecordingDbService::Last() const
{
	static const Sent none;
	if (m_sent.empty()) {
		ADD_FAILURE() << "nothing was sent";
		return none;
	}
	return m_sent.back();
}

MojErr RecordingDbService::Reply(size_t n, MojObject& payload, MojErr err)
{
	if (n >= m_sent.size()) {
		ADD_FAILURE() << "no request " << n;
		return MojErrNotFound;
	}
	return m_sent[n].request->dispatchReply(NULL, payload, err);
}

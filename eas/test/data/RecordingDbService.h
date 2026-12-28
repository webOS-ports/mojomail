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

#ifndef RECORDINGDBSERVICE_H_
#define RECORDINGDBSERVICE_H_

#include "core/MojObject.h"
#include "core/MojObjectBuilder.h"
#include "core/MojService.h"
#include "core/MojServiceRequest.h"
#include <string>
#include <vector>

/**
 * A MojService that goes nowhere: it keeps what a MojDbServiceClient sends
 * (service, method and the payload as db8 would get it) and lets a test answer
 * a request. With it the real DatabaseInterface runs without a bus.
 */
class RecordingDbService : public MojService
{
public:
	struct Sent
	{
		std::string							service;
		std::string							method;
		MojObject							payload;
		MojRefCountedPtr<MojServiceRequest>	request;
	};

	RecordingDbService();
	virtual ~RecordingDbService();

	virtual MojErr createRequest(MojRefCountedPtr<MojServiceRequest>& reqOut);
	virtual MojErr dispatch() { return MojErrNone; }

	const std::vector<Sent>& Requests() const { return m_sent; }
	// The last request sent; fails the test when there is none.
	const Sent& Last() const;
	// Answer request n as the bus would.
	MojErr Reply(size_t n, MojObject& payload, MojErr err = MojErrNone);

protected:
	virtual MojErr sendImpl(MojServiceRequest* req, const MojChar* service, const MojChar* method,
							Token& tokenOut);
	virtual MojErr cancelImpl(MojServiceRequest*) { return MojErrNone; }
	virtual MojErr dispatchReplyImpl(MojServiceRequest*, MojServiceMessage*, MojObject&, MojErr)
	{
		return MojErrNone;
	}
	virtual MojErr enableSubscriptionImpl(MojServiceMessage*) { return MojErrNone; }
	virtual MojErr removeSubscriptionImpl(MojServiceMessage*) { return MojErrNone; }

private:
	class Request;

	std::vector<Sent>	m_sent;
	Token				m_lastToken;
};

#endif /* RECORDINGDBSERVICE_H_ */

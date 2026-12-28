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


#ifndef FAKEBUS_H_
#define FAKEBUS_H_

#include "core/MojObject.h"
#include "core/MojServiceRequest.h"
#include "core/MojSignal.h"
#include <memory>
#include <string>
#include <vector>

// A request to another service that stayed in the test: what was asked, and
// the means to answer it. It is answered the way MojServiceRequest answers:
// with Signal::call(), so the slot is still connected while its handler runs,
// and is let go afterwards.
class BusCall : public MojSignalHandler
{
public:
	typedef MojServiceRequest::ReplySignal Signal;

	BusCall(Signal::SlotRef slot, const char* service, const char* method, const MojObject& payload);
	// A request that was never made: FakeBus hands it out, with a test failure,
	// where a test asks for a call there was not. Answering it does nothing.
	BusCall();

	void Reply(const MojObject& response, MojErr err = MojErrNone);
	// The response as JSON.
	void Reply(const char* json, MojErr err = MojErrNone);
	// As the bus answers a call that failed: returnValue false and the error.
	void ReplyError(MojErr err, const char* text);

	bool Answered() const { return m_answered; }
	// The caller's slot is (still) connected to this request.
	bool Holds(const MojSlotBase* slot) const;
	// The caller let go of the request before it was answered.
	bool Cancelled() const { return !m_answered && !Connected(); }

	std::string	service;
	std::string	method;
	MojObject	payload;

private:
	bool Connected() const { return m_signal.get() && m_signal->connected(); }

	MojSlotBase*			m_slot;
	std::unique_ptr<Signal>	m_signal;
	bool					m_answered;
};

typedef MojRefCountedPtr<BusCall> BusCallPtr;

// Where a test client's requests to other services go. Sending on a slot that
// is still connected to an earlier request - db8 links the slot into a second
// list and corrupts both - is refused and reported as a test failure.
class FakeBus
{
public:
	FakeBus();
	~FakeBus();

	void Send(BusCall::Signal::SlotRef slot, const char* service, const char* method,
			  const MojObject& payload);

	const std::vector<BusCallPtr>& Calls() const { return m_calls; }
	size_t Count(const std::string& method) const;
	// The n-th (0-based) call of method; fails the test when there is none.
	BusCallPtr Call(const std::string& method, size_t n = 0) const;
	// The newest call of method.
	BusCallPtr Last(const std::string& method) const;
	size_t DoubleConnects() const { return m_doubleConnects; }
	// The bus went away: requests not answered yet never will be.
	void Drop() { m_calls.clear(); }

private:
	std::vector<BusCallPtr>	m_calls;
	size_t					m_doubleConnects;
};

MojObject FromJson(const char* json);
std::string ToJson(const MojObject& obj);
MojObject StrObj(const std::string& s);
// obj[key] as a string ("" when it is missing or not a string).
std::string StrOf(const MojObject& obj, const char* key);
std::string IdStr(const MojObject& id);

#endif /* FAKEBUS_H_ */

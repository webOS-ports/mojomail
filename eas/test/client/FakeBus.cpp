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


#include "client/FakeBus.h"
#include <gtest/gtest.h>

BusCall::BusCall(Signal::SlotRef slot, const char* serviceName, const char* methodName,
				 const MojObject& payloadObj)
: service(serviceName),
  method(methodName),
  payload(payloadObj),
  m_slot(&slot),
  m_signal(new Signal(this)),
  m_answered(false)
{
	m_signal->connect(slot);
}

BusCall::BusCall()
: m_slot(NULL),
  m_answered(false)
{
}

bool BusCall::Holds(const MojSlotBase* slot) const
{
	return m_slot == slot && Connected();
}

void BusCall::Reply(const MojObject& response, MojErr err)
{
	ASSERT_FALSE(m_answered) << service << "/" << method << " was answered already";
	m_answered = true;
	if (!m_signal.get()) {
		return;
	}
	// The handler may drop the last other reference to this request.
	MojRefCountedPtr<BusCall> self(this);
	MojObject copy(response);
	(void) m_signal->call(copy, err);
	// A request with one reply is released once it has been answered.
	m_signal.reset();
}

void BusCall::Reply(const char* json, MojErr err)
{
	Reply(FromJson(json), err);
}

void BusCall::ReplyError(MojErr err, const char* text)
{
	MojObject response;
	(void) response.putBool("returnValue", false);
	(void) response.putInt("errorCode", err);
	(void) response.putString("errorText", text);
	Reply(response, err);
}

FakeBus::FakeBus()
: m_doubleConnects(0)
{
}

FakeBus::~FakeBus()
{
}

void FakeBus::Send(BusCall::Signal::SlotRef slot, const char* service, const char* method,
				   const MojObject& payload)
{
	const MojSlotBase* slotBase = &slot;
	for (size_t i = 0; i < m_calls.size(); ++i) {
		if (m_calls[i]->Holds(slotBase)) {
			++m_doubleConnects;
			ADD_FAILURE() << service << "/" << method
						  << ": the slot is still connected to an earlier request ("
						  << m_calls[i]->method << ")";
			return;
		}
	}
	m_calls.push_back(BusCallPtr(new BusCall(slot, service, method, payload)));
}

size_t FakeBus::Count(const std::string& method) const
{
	size_t count = 0;
	for (size_t i = 0; i < m_calls.size(); ++i) {
		if (m_calls[i]->method == method) {
			++count;
		}
	}
	return count;
}

BusCallPtr FakeBus::Call(const std::string& method, size_t n) const
{
	for (size_t i = 0; i < m_calls.size(); ++i) {
		if (m_calls[i]->method == method && n-- == 0) {
			return m_calls[i];
		}
	}
	ADD_FAILURE() << "no such call of " << method;
	// Something to call into, so that the test fails instead of crashing.
	return BusCallPtr(new BusCall());
}

BusCallPtr FakeBus::Last(const std::string& method) const
{
	const size_t count = Count(method);
	return Call(method, count == 0 ? 0 : count - 1);
}

MojObject FromJson(const char* json)
{
	MojObject obj;
	const MojErr err = obj.fromJson(json);
	EXPECT_EQ(MojErrNone, err) << "not JSON: " << json;
	return obj;
}

std::string ToJson(const MojObject& obj)
{
	MojString json;
	(void) obj.toJson(json);
	return std::string(json.data());
}

MojObject StrObj(const std::string& s)
{
	MojString str;
	(void) str.assign(s.c_str());
	return MojObject(str);
}

std::string StrOf(const MojObject& obj, const char* key)
{
	MojString value;
	bool found = false;
	if (obj.type() == MojObject::TypeObject && obj.get(key, value, found) == MojErrNone && found) {
		return std::string(value.data());
	}
	return std::string();
}

std::string IdStr(const MojObject& id)
{
	MojString str;
	(void) id.stringValue(str);
	return std::string(str.data());
}

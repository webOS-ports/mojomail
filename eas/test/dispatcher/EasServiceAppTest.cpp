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


// The service's configuration, as the .service file gives it with -c.

#include <gtest/gtest.h>
#include "EasServiceApp.h"
#include "client/FakeBus.h"
#include "core/MojLogEngine.h"
#include <string>

namespace {

// The engine is the process's, and a configure replaces all its levels: the
// test goes by what GTestMain.cpp set, and puts that back.
const char* const kTestLevels = "\"com.palm.eas\":\"critical\"";

struct LogLevelsRestored
{
	~LogLevelsRestored()
	{
		MojLogEngine::instance()->configure(FromJson((std::string("{\"log\":{\"levels\":{") + kTestLevels + "}}}").c_str()),
											"test");
	}
};

} // namespace

// The service file asks for info, and the service logged at notice: db8's
// MojApp::configure() does not pass the "log" section on to the log engine.
// A sync left no line in the journal.
TEST(EasServiceAppTest, TheLogLevelsOfTheServiceFileAreApplied)
{
	LogLevelsRestored restore;
	MojLogger chatty("com.palm.eas.test.chatty");
	MojLogger other("com.palm.eas.test.other");
	ASSERT_EQ(MojLogger::LevelCritical, chatty.level());

	EasServiceApp app;
	const std::string levels = std::string("{\"log\":{\"levels\":{") + kTestLevels +
							   ",\"com.palm.eas.test.chatty\":\"info\"}}}";
	EXPECT_EQ(MojErrNone, app.configure(FromJson(levels.c_str())));
	EXPECT_EQ(MojLogger::LevelInfo, chatty.level());
	EXPECT_EQ(MojLogger::LevelCritical, other.level());

	// A configuration without the section leaves the levels as they are.
	EXPECT_EQ(MojErrNone, app.configure(FromJson("{\"defaultHeartbeat\":480}")));
	EXPECT_EQ(MojLogger::LevelInfo, chatty.level());
	EXPECT_EQ(MojLogger::LevelCritical, other.level());
}

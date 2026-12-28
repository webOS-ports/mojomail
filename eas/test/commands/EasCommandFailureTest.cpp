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

// Pins the fix in commit "eas: complete a command on Failure() so a failed
// command frees its slot":
//
//   * EasCommand::Failure() must hand the command back to the CommandManager
//     (via Complete()). Before the fix the base Failure() only cleared
//     m_running, so every Sync/FolderSync/Ping/Options/Provision failure stayed
//     in the manager's active list forever (the manager caps concurrency at 10),
//     eventually wedging the client in State_Syncing with searchGal/sendMail
//     stranded. The test runs a command on a CommandManager, fails it, and
//     asserts the active slot is freed (GetActiveCommandCount() -> 0).
//
//   * EasCommand::Complete() must be idempotent (the m_completed guard), so a
//     subclass that calls Complete() after Failure() (GalSearchCommand) does not
//     double-release. The test fails the command, then calls Complete()/Failure()
//     again and asserts the listener is notified exactly once.
//
// See tests/README.md at the top of the repository.

#include <gtest/gtest.h>
#include "client/MockEasClient.h"
#include "client/CommandManager.h"
#include "commands/EasCommand.h"
#include "CommonErrors.h"

namespace {

// A minimal concrete EasCommand: Run() is a no-op and never touches the network
// or the (null-backed) client, so the command can be driven straight through
// Failure()/Complete() with no bus, database or main loop. Priority is a ctor
// argument so the HighPriority plumbing searchGal/sendMail now use can be checked.
class TestEasCommand : public EasCommand
{
public:
	TestEasCommand(EasClient& client, Priority priority = NormalPriority)
	: EasCommand(client, EasCommandType::Sync, priority) {}

	virtual void Run() {}
};

} // namespace

// Failing a command must release it from the manager's active list.
TEST(EasCommandFailureTest, FailureFreesTheActiveSlot)
{
	MojRefCountedPtr<MockEasClient> clientRef(new MockEasClient());
	MockEasClient& client = *clientRef;
	CommandManager& manager = client.GetCommandManager();

	MojRefCountedPtr<TestEasCommand> cmd(new TestEasCommand(client));
	manager.RunCommand(CommandManager::CommandPtr(cmd.get()));
	ASSERT_EQ(1, manager.GetActiveCommandCount());
	ASSERT_EQ(0, client.CompleteCount());

	cmd->Failure(MailError::INTERNAL_ERROR, "transient sync error");

	// The fix: Failure() -> Complete() -> listener CommandComplete -> the manager
	// drops the command from its active list. Without the Complete() call in
	// Failure() this stays 1 — the leaked slot the commit is about.
	EXPECT_EQ(0, manager.GetActiveCommandCount());
	EXPECT_EQ(1, client.CompleteCount());
}

// Ten failing commands must free all ten slots, not wedge the manager (which the
// real client bounds at 10 concurrent commands).
TEST(EasCommandFailureTest, RepeatedFailuresDoNotLeakSlots)
{
	MojRefCountedPtr<MockEasClient> clientRef(new MockEasClient());
	MockEasClient& client = *clientRef;
	CommandManager& manager = client.GetCommandManager();

	std::vector<MojRefCountedPtr<TestEasCommand> > cmds;
	for (int i = 0; i < 10; ++i) {
		MojRefCountedPtr<TestEasCommand> cmd(new TestEasCommand(client));
		cmds.push_back(cmd);
		manager.RunCommand(CommandManager::CommandPtr(cmd.get()));
	}
	ASSERT_EQ(10, manager.GetActiveCommandCount());

	for (int i = 0; i < 10; ++i) {
		cmds[i]->Failure(MailError::INTERNAL_ERROR, "ping drop");
	}

	EXPECT_EQ(0, manager.GetActiveCommandCount());
	EXPECT_EQ(10, client.CompleteCount());
}

// Complete() is idempotent: Failure() then Complete()/Failure() again notifies
// the listener (and releases the command) exactly once.
TEST(EasCommandFailureTest, CompleteIsIdempotent)
{
	MojRefCountedPtr<MockEasClient> clientRef(new MockEasClient());
	MockEasClient& client = *clientRef;
	CommandManager& manager = client.GetCommandManager();

	MojRefCountedPtr<TestEasCommand> cmd(new TestEasCommand(client));
	manager.RunCommand(CommandManager::CommandPtr(cmd.get()));

	cmd->Failure(MailError::INTERNAL_ERROR, "invalid sync key");  // Complete() #1
	ASSERT_EQ(1, client.CompleteCount());
	ASSERT_EQ(0, manager.GetActiveCommandCount());

	// A subclass's own Complete() after Failure() (e.g. GalSearchCommand), and a
	// second Failure(), must be no-ops thanks to the m_completed guard.
	cmd->Complete();
	cmd->Failure(MailError::INTERNAL_ERROR, "again");

	EXPECT_EQ(1, client.CompleteCount());
	EXPECT_EQ(0, manager.GetActiveCommandCount());
}

// Calling Complete() twice directly also notifies the listener only once.
TEST(EasCommandFailureTest, DoubleCompleteNotifiesOnce)
{
	MojRefCountedPtr<MockEasClient> clientRef(new MockEasClient());
	MockEasClient& client = *clientRef;
	CommandManager& manager = client.GetCommandManager();

	MojRefCountedPtr<TestEasCommand> cmd(new TestEasCommand(client));
	manager.RunCommand(CommandManager::CommandPtr(cmd.get()));

	cmd->Complete();
	cmd->Complete();

	EXPECT_EQ(1, client.CompleteCount());
	EXPECT_EQ(0, manager.GetActiveCommandCount());
}

// The user-initiated commands (searchGal, sendMail) are queued at HighPriority so
// they jump ahead of a backlog of background Sync/Ping commands.
TEST(EasCommandFailureTest, HighPriorityIsCarriedThrough)
{
	MojRefCountedPtr<MockEasClient> clientRef(new MockEasClient());
	MockEasClient& client = *clientRef;

	MojRefCountedPtr<TestEasCommand> high(new TestEasCommand(client, Command::HighPriority));
	MojRefCountedPtr<TestEasCommand> normal(new TestEasCommand(client));

	EXPECT_EQ(Command::HighPriority, high->GetPriority());
	EXPECT_EQ(Command::NormalPriority, normal->GetPriority());
}

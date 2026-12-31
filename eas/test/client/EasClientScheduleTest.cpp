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


// How often an account syncs: syncFrequencyMins in its record, which the
// email app's Account Settings write. Push (-1), every so many minutes, or
// only when asked (0). What the client asks of the activity manager for each
// (the scheduled sync, the watch on the settings), what it does when the
// settings change under it, and that its own saves leave them alone.

#include <gtest/gtest.h>
#include "client/TestEasClient.h"
#include <string>
#include <vector>

namespace {

const char* const kSyncName = "EAS scheduled sync/accountId=\"account-1\"";
const char* const kWatchName = "EAS preferences watch/accountId=\"account-1\"";

MojObject Child(const MojObject& obj, const char* key)
{
	MojObject child;
	(void) obj.get(key, child);
	return child;
}

// The requests of method to the activity manager that name this activity
// ("create" by activity.name, "cancel" by activityName), oldest first.
std::vector<BusCallPtr> ActivityCalls(const FakeBus& bus, const std::string& method, const std::string& name)
{
	std::vector<BusCallPtr> found;
	const std::vector<BusCallPtr>& calls = bus.Calls();
	for (size_t i = 0; i < calls.size(); ++i) {
		if (calls[i]->service != "com.palm.activitymanager" || calls[i]->method != method) {
			continue;
		}
		const std::string named = method == "create"
			? StrOf(Child(calls[i]->payload, "activity"), "name")
			: StrOf(calls[i]->payload, "activityName");
		if (named == name) {
			found.push_back(calls[i]);
		}
	}
	return found;
}

size_t Creates(const ClientFixture& f, const char* name) { return ActivityCalls(f.bus, "create", name).size(); }
size_t Cancels(const ClientFixture& f, const char* name) { return ActivityCalls(f.bus, "cancel", name).size(); }

// The interval of the newest scheduled sync asked for; "" when there is none.
std::string Interval(const ClientFixture& f)
{
	const std::vector<BusCallPtr> calls = ActivityCalls(f.bus, "create", kSyncName);
	if (calls.empty()) {
		return "";
	}
	return StrOf(Child(Child(calls.back()->payload, "activity"), "schedule"), "interval");
}

// The EasConfigRev the newest watch waits to be passed; -1 when there is none.
MojInt64 WatchedRev(const ClientFixture& f)
{
	const std::vector<BusCallPtr> calls = ActivityCalls(f.bus, "create", kWatchName);
	if (calls.empty()) {
		return -1;
	}
	const MojObject query = Child(Child(Child(Child(calls.back()->payload, "activity"), "trigger"), "params"), "query");
	MojObject where;
	if (!query.get("where", where)) {
		return -1;
	}
	for (MojObject::ConstArrayIterator it = where.arrayBegin(); it != where.arrayEnd(); ++it) {
		if (StrOf(*it, "prop") == "EasConfigRev") {
			MojInt64 rev = -1;
			(void) it->get("val", rev);
			return rev;
		}
	}
	return -1;
}

// The account's record, as the app's Account Settings change it.
void WriteSettings(ClientFixture& f, const char* json)
{
	MojObject id;
	ASSERT_TRUE(f.AccountRow().get("_id", id));
	f.db->Merge(id, json);
}

// A client that has read its account from the record, with the inbox in
// hand, idle. (MakeIdle() gives it an account that was never stored.)
void LoadIdle(ClientFixture& f, int syncFrequencyMins)
{
	f.StoreAccount("16.1", "policy-9", "F7", syncFrequencyMins);
	f.StoreFolder("5", "Inbox", EasFolderType::DefaultInbox);
	f.client->PreferencesChanged();
	f.Settle();
	ASSERT_EQ(EasClient::State_Idle, f.client->GetState());
	f.client->LoadFoldersFromDatabase();
	f.Settle();
	ASSERT_EQ(EasClient::State_Idle, f.client->GetState());
	ASSERT_EQ(1u, f.client->Folders().size());
}

} // namespace

// ---------------------------------------------------------------------------
// The scheduled sync
// ---------------------------------------------------------------------------

// The account was set to 15 minutes and nothing ever synced it on that: the
// only thing that did was the token refresh, about once an hour.
TEST(EasClientScheduleTest, AnAccountOnAnIntervalIsSyncedByAnActivity)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly(), 15);

	const std::vector<BusCallPtr> calls = ActivityCalls(f.bus, "create", kSyncName);
	ASSERT_EQ(1u, calls.size());
	const MojObject payload = calls[0]->payload;
	bool flag = false;
	EXPECT_TRUE(payload.get("start", flag) && flag);
	EXPECT_TRUE(payload.get("replace", flag) && flag);

	const MojObject activity = Child(payload, "activity");
	EXPECT_EQ("15m", StrOf(Child(activity, "schedule"), "interval"));
	EXPECT_EQ("palm://com.palm.eas/syncAccount", StrOf(Child(activity, "callback"), "method"));
	EXPECT_EQ("account-1", StrOf(Child(Child(activity, "callback"), "params"), "accountId"));
	const MojObject type = Child(activity, "type");
	EXPECT_TRUE(type.get("persist", flag) && flag);
	EXPECT_TRUE(type.get("explicit", flag) && flag);
	EXPECT_TRUE(Child(activity, "requirements").get("internet", flag) && flag);

	EXPECT_EQ(0u, Cancels(f, kSyncName));
	// And no push next to it.
	f.client->StartPing();
	EXPECT_TRUE(f.client->pings.empty());
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
}

TEST(EasClientScheduleTest, APushAccountHasNoSchedule)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly(), EasAccount::SYNC_PUSH);
	EXPECT_EQ(0u, Creates(f, kSyncName));
	// One an earlier setting left, or an earlier run of the service, goes.
	EXPECT_EQ(1u, Cancels(f, kSyncName));

	f.client->StartPing();
	EXPECT_EQ(1u, f.client->pings.size());
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
}

// 0 is "manual" in the record, as the app writes it. The client took it for
// push, and -1, the app's push, for "not push".
TEST(EasClientScheduleTest, AManualAccountNeitherPushesNorIsScheduled)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly(), EasAccount::SYNC_MANUAL);
	EXPECT_EQ(0u, Creates(f, kSyncName));
	EXPECT_EQ(1u, Cancels(f, kSyncName));

	f.client->StartPing();
	EXPECT_TRUE(f.client->pings.empty());
	EXPECT_FALSE(f.client->PushWanted());

	// It syncs when it is asked to, and is idle again afterwards.
	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(1u, f.client->syncs.size());
	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_TRUE(f.client->pings.empty());
}

TEST(EasClientScheduleTest, AnAccountIsPushUnlessItsRecordSaysOtherwise)
{
	EasAccount account;
	EXPECT_EQ(EasAccount::SYNC_PUSH, account.GetSyncFrequency());
	EXPECT_TRUE(account.IsPush());
	EXPECT_EQ(0, account.GetSyncIntervalMins());

	MojObject row = FromJson("{\"_id\":\"a\",\"accountId\":\"account-1\",\"syncFrequencyMins\":0}");
	account.FromDatabase(row);
	EXPECT_FALSE(account.IsPush());
	EXPECT_EQ(0, account.GetSyncIntervalMins());

	row = FromJson("{\"_id\":\"a\",\"accountId\":\"account-1\",\"syncFrequencyMins\":30,\"EasConfigRev\":77}");
	account.FromDatabase(row);
	EXPECT_FALSE(account.IsPush());
	EXPECT_EQ(30, account.GetSyncIntervalMins());
	EXPECT_EQ(77, account.GetConfigRev());
}

TEST(EasClientScheduleTest, TheActivityManagerIsToldOnceForASetting)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly(), 15);
	// A token refresh sets the account again, about once an hour.
	f.client->SetAccount(f.client->GetAccount());
	f.client->SetAccount(f.client->GetAccount());
	EXPECT_EQ(1u, Creates(f, kSyncName));
	EXPECT_EQ(1u, Creates(f, kWatchName));
	EXPECT_EQ(0u, f.bus.DoubleConnects());
}

TEST(EasClientScheduleTest, AScheduleThatWasRefusedIsAskedForAgain)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly(), 15);
	ActivityCalls(f.bus, "create", kSyncName)[0]->ReplyError(MojErrInternal, "no");
	ActivityCalls(f.bus, "create", kWatchName)[0]->ReplyError(MojErrInternal, "no");

	f.client->SetAccount(f.client->GetAccount());
	EXPECT_EQ(2u, Creates(f, kSyncName));
	EXPECT_EQ(2u, Creates(f, kWatchName));

	// Accepted: not again.
	ActivityCalls(f.bus, "create", kSyncName)[1]->Reply("{\"returnValue\":true,\"activityId\":7}");
	ActivityCalls(f.bus, "create", kWatchName)[1]->Reply("{\"returnValue\":true,\"activityId\":8}");
	f.client->SetAccount(f.client->GetAccount());
	EXPECT_EQ(2u, Creates(f, kSyncName));
	EXPECT_EQ(2u, Creates(f, kWatchName));
}

TEST(EasClientScheduleTest, ARequestThatCannotBeSentIsAskedForAgain)
{
	ClientFixture f;
	f.client->FailNextSend();
	f.MakeIdle(InboxOnly(), 15);
	EXPECT_EQ(0u, Creates(f, kSyncName));
	f.client->SetAccount(f.client->GetAccount());
	EXPECT_EQ(1u, Creates(f, kSyncName));
}

// Nothing here waits for the activity manager: a request to it that cannot be
// sent is noted, and what it was for is asked again where that can be.
TEST(EasClientScheduleTest, ARequestToTheActivityManagerThatCannotBeSentIsNoted)
{
	ClientFixture f;
	// The cancel of a schedule there may be.
	f.client->FailNextSend();
	f.MakeIdle(InboxOnly(), EasAccount::SYNC_PUSH);
	EXPECT_EQ(0u, Cancels(f, kSyncName));
	EXPECT_EQ(1u, Creates(f, kWatchName));

	// The watch, for settings that have changed since.
	f.client->GetAccount()->SetConfigRev(41);
	f.client->FailNextSend();
	f.client->SetAccount(f.client->GetAccount());
	EXPECT_EQ(1u, Creates(f, kWatchName));
	f.client->SetAccount(f.client->GetAccount());
	EXPECT_EQ(2u, Creates(f, kWatchName));
	EXPECT_EQ(41, WatchedRev(f));

	// Giving a scheduled sync's activity back.
	f.client->FailNextSend();
	f.client->ScheduledSyncStarted(5);
	EXPECT_EQ(0u, f.bus.Count("complete"));
	f.client->ScheduledSyncStarted(6);
	EXPECT_EQ(1u, f.bus.Count("complete"));
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
}

// The activity manager has its own intervals and takes no others.
TEST(EasClientScheduleTest, AnIntervalIsOneTheActivityManagerHas)
{
	EXPECT_STREQ("5m", EasClient::ScheduleInterval(1));
	EXPECT_STREQ("5m", EasClient::ScheduleInterval(5));
	EXPECT_STREQ("10m", EasClient::ScheduleInterval(6));
	EXPECT_STREQ("10m", EasClient::ScheduleInterval(10));
	EXPECT_STREQ("15m", EasClient::ScheduleInterval(15));
	EXPECT_STREQ("30m", EasClient::ScheduleInterval(30));
	EXPECT_STREQ("1h", EasClient::ScheduleInterval(60));
	EXPECT_STREQ("3h", EasClient::ScheduleInterval(61));
	EXPECT_STREQ("6h", EasClient::ScheduleInterval(360));
	EXPECT_STREQ("12h", EasClient::ScheduleInterval(720));
	EXPECT_STREQ("1d", EasClient::ScheduleInterval(1440));
	EXPECT_STREQ("1d", EasClient::ScheduleInterval(100000));
}

// The activity comes again only when it has been completed.
TEST(EasClientScheduleTest, TheScheduledSyncsActivityIsGivenBackToComeAgain)
{
	ClientFixture f;
	f.MakeIdle(InboxOnly(), 15);
	f.client->ScheduledSyncStarted(4711);

	const BusCallPtr complete = f.bus.Last("complete");
	EXPECT_EQ("com.palm.activitymanager", complete->service);
	MojInt64 id = 0;
	EXPECT_TRUE(complete->payload.get("activityId", id));
	EXPECT_EQ(4711, id);
	bool restart = false;
	EXPECT_TRUE(complete->payload.get("restart", restart) && restart);

	// The next one, with the first not answered yet.
	f.client->ScheduledSyncStarted(4712);
	EXPECT_EQ(2u, f.bus.Count("complete"));
	EXPECT_EQ(0u, f.bus.DoubleConnects());
}

// ---------------------------------------------------------------------------
// The watch on the settings, and a change of them
// ---------------------------------------------------------------------------

TEST(EasClientScheduleTest, TheSettingsOfTheRecordAreWatched)
{
	ClientFixture f;
	LoadIdle(f, 15);

	const std::vector<BusCallPtr> calls = ActivityCalls(f.bus, "create", kWatchName);
	ASSERT_EQ(1u, calls.size());
	const MojObject activity = Child(calls[0]->payload, "activity");
	EXPECT_EQ("palm://com.palm.eas/accountPreferencesChanged", StrOf(Child(activity, "callback"), "method"));
	EXPECT_EQ("account-1", StrOf(Child(Child(activity, "callback"), "params"), "accountId"));
	const MojObject trigger = Child(activity, "trigger");
	EXPECT_EQ("palm://com.palm.db/watch", StrOf(trigger, "method"));
	EXPECT_EQ("com.palm.eas.account:1", StrOf(Child(Child(trigger, "params"), "query"), "from"));

	// It waits for a change after the one the record has.
	MojObject id;
	ASSERT_TRUE(f.AccountRow().get("_id", id));
	const MojInt64 rev = f.db->Int(id, "EasConfigRev");
	EXPECT_GT(rev, 0);
	EXPECT_EQ(rev, WatchedRev(f));
	EXPECT_EQ("15m", Interval(f));
}

TEST(EasClientScheduleTest, ASettingFromAnIntervalToPushStartsPushAndEndsTheSchedule)
{
	ClientFixture f;
	LoadIdle(f, 15);
	ASSERT_EQ(1u, Creates(f, kSyncName));
	const MojInt64 watched = WatchedRev(f);

	WriteSettings(f, "{\"syncFrequencyMins\":-1}");
	f.client->PreferencesChanged();
	f.Settle();

	EXPECT_TRUE(f.client->GetAccount()->IsPush());
	EXPECT_EQ(1u, Cancels(f, kSyncName));
	EXPECT_EQ(EasClient::State_Pinging, f.client->GetState());
	EXPECT_EQ(1u, f.client->pings.size());
	// The watch waits for the change after this one.
	EXPECT_EQ(2u, Creates(f, kWatchName));
	EXPECT_GT(WatchedRev(f), watched);
}

TEST(EasClientScheduleTest, ASettingFromPushToAnIntervalEndsPushAndSchedules)
{
	ClientFixture f;
	LoadIdle(f, EasAccount::SYNC_PUSH);
	f.client->StartPing();
	ASSERT_EQ(EasClient::State_Pinging, f.client->GetState());

	WriteSettings(f, "{\"syncFrequencyMins\":30}");
	f.client->PreferencesChanged();
	f.Settle();

	EXPECT_EQ(30, f.client->GetAccount()->GetSyncFrequency());
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_FALSE(f.client->PingActive());
	EXPECT_FALSE(f.client->PushWanted());
	EXPECT_TRUE(f.client->pings[0]->IsTransferAborted());
	EXPECT_EQ("30m", Interval(f));
	EXPECT_EQ(1u, f.client->pings.size());
}

TEST(EasClientScheduleTest, AnotherIntervalReplacesTheSchedule)
{
	ClientFixture f;
	LoadIdle(f, 15);
	WriteSettings(f, "{\"syncFrequencyMins\":60}");
	f.client->PreferencesChanged();
	f.Settle();

	EXPECT_EQ(2u, Creates(f, kSyncName));
	EXPECT_EQ("1h", Interval(f));
	EXPECT_EQ(0u, Cancels(f, kSyncName));
	EXPECT_TRUE(f.client->pings.empty());
	EXPECT_TRUE(f.client->syncs.empty());
}

TEST(EasClientScheduleTest, ASettingToManualEndsPushAndTheSchedule)
{
	ClientFixture f;
	LoadIdle(f, 15);
	WriteSettings(f, "{\"syncFrequencyMins\":0}");
	f.client->PreferencesChanged();
	f.Settle();
	EXPECT_EQ(1u, Cancels(f, kSyncName));
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_TRUE(f.client->pings.empty());

	// And from push.
	ClientFixture g;
	LoadIdle(g, EasAccount::SYNC_PUSH);
	g.client->StartPing();
	ASSERT_EQ(EasClient::State_Pinging, g.client->GetState());
	WriteSettings(g, "{\"syncFrequencyMins\":0}");
	g.client->PreferencesChanged();
	g.Settle();
	EXPECT_EQ(EasClient::State_Idle, g.client->GetState());
	EXPECT_FALSE(g.client->PushWanted());
	EXPECT_EQ(0u, Creates(g, kSyncName));
}

// The window is the filter of every Sync; a longer one has mail to fetch.
TEST(EasClientScheduleTest, AChangedSyncWindowSyncsTheAccount)
{
	ClientFixture f;
	LoadIdle(f, 15);
	WriteSettings(f, "{\"syncWindowDays\":30}");
	f.client->PreferencesChanged();
	f.Settle();

	EXPECT_EQ(30, f.client->GetAccount()->GetSyncWindow());
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());
	ASSERT_EQ(1u, f.client->syncs.size());
	// The schedule is as it was.
	EXPECT_EQ(1u, Creates(f, kSyncName));
	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
}

TEST(EasClientScheduleTest, ASettingThatIsNotOursChangesNothing)
{
	ClientFixture f;
	LoadIdle(f, 15);
	const size_t busCalls = f.bus.Calls().size();
	// A signature is not in the revSet; the watch would not even fire.
	WriteSettings(f, "{\"signature\":\"-- \\nme\"}");
	f.client->PreferencesChanged();
	f.Settle();
	EXPECT_EQ(busCalls, f.bus.Calls().size());
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_TRUE(f.client->syncs.empty());
}

// The watch's callback can be the first request after the service started.
TEST(EasClientScheduleTest, AChangeReachingAClientWithoutItsAccountLoadsIt)
{
	ClientFixture f;
	f.StoreAccount("16.1", "policy-9", "F7", 30);
	f.client->PreferencesChanged();
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	f.Settle();

	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_EQ("30m", Interval(f));
	EXPECT_EQ(1u, Creates(f, kWatchName));
	// It is a change of settings, not a request to sync.
	EXPECT_EQ(0u, f.client->CommandsMade());
}

TEST(EasClientScheduleTest, AChangeWhileTheAccountIsSyncingWaitsForNothing)
{
	ClientFixture f;
	LoadIdle(f, EasAccount::SYNC_PUSH);
	f.client->SyncAccount();
	f.Settle();
	ASSERT_EQ(EasClient::State_Syncing, f.client->GetState());

	WriteSettings(f, "{\"syncFrequencyMins\":15}");
	f.client->PreferencesChanged();
	f.Settle();
	EXPECT_EQ("15m", Interval(f));
	EXPECT_EQ(EasClient::State_Syncing, f.client->GetState());

	// The sync ends, and no push follows it.
	f.AnswerSyncs();
	EXPECT_EQ(EasClient::State_Idle, f.client->GetState());
	EXPECT_TRUE(f.client->pings.empty());
}

TEST(EasClientScheduleTest, ASecondChangeBeforeTheFirstIsReadReplacesIt)
{
	ClientFixture f;
	LoadIdle(f, 15);
	WriteSettings(f, "{\"syncFrequencyMins\":30}");
	f.client->PreferencesChanged();
	f.client->PreferencesChanged();
	f.Settle();
	EXPECT_EQ(0u, f.db->DoubleConnects());
	EXPECT_EQ("30m", Interval(f));
	EXPECT_EQ(2u, Creates(f, kSyncName));
}

TEST(EasClientScheduleTest, ARecordThatCannotBeReadLeavesTheSettingsAsTheyAre)
{
	ClientFixture f;
	LoadIdle(f, 15);
	WriteSettings(f, "{\"syncFrequencyMins\":30}");
	f.db->FailNext("GetAccount", MojErrInternal);
	f.client->PreferencesChanged();
	f.Settle();
	EXPECT_EQ(15, f.client->GetAccount()->GetSyncFrequency());
	EXPECT_EQ(1u, Creates(f, kSyncName));

	f.db->RefuseNext("GetAccount", MojErrInternal);
	f.client->PreferencesChanged();
	f.Settle();
	EXPECT_EQ(15, f.client->GetAccount()->GetSyncFrequency());
}

// ---------------------------------------------------------------------------
// Out of service
// ---------------------------------------------------------------------------

TEST(EasClientScheduleTest, ADisabledAccountTakesTheSettingAndGoesByItWhenEnabled)
{
	ClientFixture f;
	LoadIdle(f, 15);
	f.client->Disable();
	const size_t busCalls = f.bus.Calls().size();

	WriteSettings(f, "{\"syncFrequencyMins\":60}");
	f.client->PreferencesChanged();
	f.Settle();
	EXPECT_EQ(60, f.client->GetAccount()->GetSyncFrequency());
	EXPECT_EQ(busCalls, f.bus.Calls().size());

	f.client->Enable();
	f.Settle();
	EXPECT_EQ("1h", Interval(f));
}

TEST(EasClientScheduleTest, ADeletedAccountLosesItsActivities)
{
	ClientFixture f;
	LoadIdle(f, 15);
	f.client->PurgeAccountData();
	EXPECT_EQ(1u, Cancels(f, kSyncName));
	EXPECT_EQ(1u, Cancels(f, kWatchName));
	f.Settle();
}

// A request that is waited for holds the client, and the activity manager's
// answers are only noted: a client taken out of service lets go of them.
TEST(EasClientScheduleTest, AClientTakenDownWaitsForNoAnswerOfTheActivityManager)
{
	const int live = TestEasClient::Live();
	{
		ClientFixture f;
		LoadIdle(f, 15);
		f.client->ScheduledSyncStarted(1);
		const std::vector<BusCallPtr> calls = f.bus.Calls();
		f.client->Shutdown();
		for (size_t i = 0; i < calls.size(); ++i) {
			if (calls[i]->service == "com.palm.activitymanager") {
				EXPECT_TRUE(calls[i]->Cancelled()) << calls[i]->method;
			}
		}
		f.client.reset();
		EXPECT_EQ(live, TestEasClient::Live());
	}
}

// ---------------------------------------------------------------------------
// The settings are the user's: a save leaves them alone
// ---------------------------------------------------------------------------

// The record was put whole with the fields the service knows, so what the
// app had written into it was gone after the next save, about once an hour.
TEST(EasClientScheduleTest, ASaveKeepsWhatAccountSettingsWrote)
{
	ClientFixture f;
	LoadIdle(f, 15);
	// Written behind the client's back: it still has 15 minutes and 3 days.
	WriteSettings(f, "{\"syncFrequencyMins\":60,\"syncWindowDays\":30,\"signature\":\"-- \\nme\","
					 "\"notifications\":{\"enabled\":true}}");

	f.client->GetAccount()->SetAccessToken("token-2");
	f.client->SaveAccountToDatabase();
	f.Settle();

	const MojObject row = f.AccountRow();
	EXPECT_EQ("token-2", StrOf(row, "accessToken"));
	MojInt64 value = 0;
	EXPECT_TRUE(row.get("syncFrequencyMins", value));
	EXPECT_EQ(60, value);
	EXPECT_TRUE(row.get("syncWindowDays", value));
	EXPECT_EQ(30, value);
	EXPECT_EQ("-- \nme", StrOf(row, "signature"));
	EXPECT_TRUE(row.contains("notifications"));
	EXPECT_EQ(1u, f.AccountRows().size());

	const MojObject sent = f.db->CallArgs("SaveAccount", f.db->CallCount("SaveAccount") - 1);
	EXPECT_TRUE(sent.contains("_id"));
	EXPECT_FALSE(sent.contains("_rev"));
	EXPECT_FALSE(sent.contains("syncFrequencyMins"));
	EXPECT_FALSE(sent.contains("syncWindowDays"));
}

// A new record gets them once: push, as the app shows a new account.
TEST(EasClientScheduleTest, ANewRecordStartsAsPush)
{
	ClientFixture f;
	f.client->SetAccount(f.NewAccount());
	f.client->SaveAccountToDatabase();
	f.Settle();
	ASSERT_EQ(1u, f.AccountRows().size());
	MojInt64 value = 0;
	EXPECT_TRUE(f.AccountRow().get("syncFrequencyMins", value));
	EXPECT_EQ(-1, value);
	EXPECT_TRUE(f.AccountRow().contains("syncWindowDays"));
}

// A token refresh reads the record first: what the app wrote since counts.
TEST(EasClientScheduleTest, ATokenRefreshGoesByTheSettingsInTheRecord)
{
	ClientFixture f;
	LoadIdle(f, 15);
	WriteSettings(f, "{\"syncFrequencyMins\":360}");

	f.client->SeedAccount(f.NewAccount("token-2"));
	f.Settle();
	EXPECT_EQ(360, f.client->GetAccount()->GetSyncFrequency());
	EXPECT_EQ("6h", Interval(f));
	MojInt64 value = 0;
	EXPECT_TRUE(f.AccountRow().get("syncFrequencyMins", value));
	EXPECT_EQ(360, value);
	EXPECT_EQ("token-2", StrOf(f.AccountRow(), "accessToken"));
}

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

// What EasEventAdapter, EasContactAdapter and EasTaskAdapter put inside the
// <ApplicationData> of an uploaded Add/Change. The expectations follow
// MS-ASCAL, MS-ASCNTC and MS-ASTASK; the calendar ones for 16.x were checked
// against Exchange Online, which answers Status 6 to an Add with a DtStamp.

#include <gtest/gtest.h>
#include <cstdlib>
#include <ctime>
#include <map>
#include <string>
#include <vector>
#include "core/MojObject.h"
#include "data/EasContactAdapter.h"
#include "data/EasEventAdapter.h"
#include "data/EasTaskAdapter.h"
#include "wbxml/EasTagCode.h"
#include "wbxml/WbxmlEncoder.h"
#include "wbxml/WbxmlParser.h"

namespace {

// Records every element of a document as (tag, text); containers have "".
class Recorder : public WbxmlContentHandler
{
public:
    void StartElement(EasTagCode::EasTag tag)
    {
        m_order.push_back(tag);
        m_open.push_back(tag);
    }
    void EndElement(EasTagCode::EasTag) { if (!m_open.empty()) m_open.pop_back(); }
    void Text(const std::string& text) { if (!m_open.empty()) m_text[m_open.back()] = text; }
    void OpaqueData(const std::vector<unsigned char>&) {}

    bool Has(EasTagCode::EasTag tag) const
    {
        for (size_t i = 0; i < m_order.size(); ++i) {
            if (m_order[i] == tag) return true;
        }
        return false;
    }
    std::string TextOf(EasTagCode::EasTag tag) const
    {
        std::map<EasTagCode::EasTag, std::string>::const_iterator it = m_text.find(tag);
        return it == m_text.end() ? std::string() : it->second;
    }

    std::vector<EasTagCode::EasTag>             m_order;
    std::vector<EasTagCode::EasTag>             m_open;
    std::map<EasTagCode::EasTag, std::string>   m_text;
};

MojObject FromJson(const char* json)
{
    MojObject obj;
    EXPECT_EQ(MojErrNone, obj.fromJson(json));
    return obj;
}

// Wrap what an adapter writes in <ApplicationData> and parse it back.
template <class Fn>
void Encode(Fn fn, Recorder& out)
{
    WbxmlEncoder encoder;
    encoder.StartTag(EasTagCode::AirSync_ApplicationData);
    fn(encoder);
    encoder.EndTag(EasTagCode::AirSync_ApplicationData);
    const std::vector<unsigned char> wbxml = encoder.GetWbxml();
    WbxmlParser parser(out);
    ASSERT_TRUE(parser.HandleInput(reinterpret_cast<const char*>(wbxml.data()),
                                   static_cast<unsigned int>(wbxml.size())));
}

struct EventEncoder
{
    EventEncoder(const MojObject& o, double v, bool add) : obj(o), version(v), isAdd(add) {}
    void operator()(WbxmlEncoder& e) const { EasEventAdapter::EncodeToWbxml(obj, e, version, isAdd); }
    MojObject obj; double version; bool isAdd;
};
struct TaskEncoder
{
    explicit TaskEncoder(const MojObject& o) : obj(o) {}
    void operator()(WbxmlEncoder& e) const { EasTaskAdapter::EncodeToWbxml(obj, e); }
    MojObject obj;
};
struct ContactEncoder
{
    explicit ContactEncoder(const MojObject& o) : obj(o) {}
    void operator()(WbxmlEncoder& e) const { EasContactAdapter::EncodeToWbxml(obj, e); }
    MojObject obj;
};
struct SupportedEncoder
{
    void operator()(WbxmlEncoder& e) const { EasContactAdapter::EncodeSupported(e); }
};

// 2026-12-28 12:00:00 UTC .. 13:00:00 UTC
const char* const kEvent =
    "{\"_id\":\"OYan62Aopkk\",\"subject\":\"Review\",\"location\":\"Room A\","
    "\"note\":\"bring laptop\",\"dtstart\":1798459200000,\"dtend\":1798462800000,"
    "\"allDay\":false}";

}  // namespace

TEST(EasPimEncoderTest, EventAdd16FollowsAscal)
{
    Recorder r;
    Encode(EventEncoder(FromJson(kEvent), 16.1, true), r);

    EXPECT_EQ("Review", r.TextOf(EasTagCode::Calendar_Subject));
    EXPECT_EQ("20261228T120000Z", r.TextOf(EasTagCode::Calendar_StartTime));
    EXPECT_EQ("20261228T130000Z", r.TextOf(EasTagCode::Calendar_EndTime));
    EXPECT_EQ("0", r.TextOf(EasTagCode::Calendar_AllDayEvent));
    EXPECT_TRUE(r.Has(EasTagCode::Calendar_TimeZone));
    // 16.x: location is an AirSyncBase container, not calendar:Location.
    EXPECT_TRUE(r.Has(EasTagCode::AirSyncBase_Location));
    EXPECT_EQ("Room A", r.TextOf(EasTagCode::AirSyncBase_DisplayName));
    EXPECT_FALSE(r.Has(EasTagCode::Calendar_Location));
    // 16.x: the client must not send DtStamp or UID; ClientUid identifies an Add.
    EXPECT_FALSE(r.Has(EasTagCode::Calendar_DtStamp));
    EXPECT_FALSE(r.Has(EasTagCode::Calendar_UID));
    EXPECT_EQ("OYan62Aopkk", r.TextOf(EasTagCode::Calendar_ClientUid));
    EXPECT_EQ("bring laptop", r.TextOf(EasTagCode::AirSyncBase_Data));
    EXPECT_EQ("1", r.TextOf(EasTagCode::AirSyncBase_Type));
}

TEST(EasPimEncoderTest, EventChange16HasNoClientUid)
{
    Recorder r;
    Encode(EventEncoder(FromJson(kEvent), 16.1, false), r);
    EXPECT_FALSE(r.Has(EasTagCode::Calendar_ClientUid));
    EXPECT_FALSE(r.Has(EasTagCode::Calendar_DtStamp));
    EXPECT_EQ("Review", r.TextOf(EasTagCode::Calendar_Subject));
}

TEST(EasPimEncoderTest, Event14KeepsDtStampAndPlainLocation)
{
    Recorder r;
    Encode(EventEncoder(FromJson(kEvent), 14.1, true), r);
    EXPECT_TRUE(r.Has(EasTagCode::Calendar_DtStamp));
    EXPECT_EQ("Room A", r.TextOf(EasTagCode::Calendar_Location));
    EXPECT_FALSE(r.Has(EasTagCode::AirSyncBase_Location));
    EXPECT_FALSE(r.Has(EasTagCode::Calendar_ClientUid));
}

TEST(EasPimEncoderTest, AllDayEvent16HasNoTimeZoneAndNoTimeOfDay)
{
    MojObject ev = FromJson(kEvent);
    ev.putBool("allDay", true);
    Recorder r;
    Encode(EventEncoder(ev, 16.1, true), r);
    EXPECT_EQ("1", r.TextOf(EasTagCode::Calendar_AllDayEvent));
    EXPECT_FALSE(r.Has(EasTagCode::Calendar_TimeZone));
    const std::string start = r.TextOf(EasTagCode::Calendar_StartTime);
    const std::string end = r.TextOf(EasTagCode::Calendar_EndTime);
    ASSERT_EQ(16u, start.size());
    ASSERT_EQ(16u, end.size());
    EXPECT_EQ("T000000Z", start.substr(8));
    EXPECT_EQ("T000000Z", end.substr(8));
    EXPECT_LT(start, end);

    Recorder r14;
    Encode(EventEncoder(ev, 14.1, true), r14);
    EXPECT_TRUE(r14.Has(EasTagCode::Calendar_TimeZone));
}

TEST(EasPimEncoderTest, EventMarkupNoteIsNotUploaded)
{
    MojObject ev = FromJson(kEvent);
    ev.putString("note", "<html><body>x</body></html>");
    Recorder r;
    Encode(EventEncoder(ev, 16.1, false), r);
    EXPECT_FALSE(r.Has(EasTagCode::AirSyncBase_Body));
}

TEST(EasPimEncoderTest, TaskUsesAppProperties)
{
    // "subject" and "notes" are what the Tasks app edits; a stale "summary"
    // copy must not win. 1798545600000 = 2026-12-29 12:00:00 UTC.
    Recorder r;
    Encode(TaskEncoder(FromJson(
        "{\"subject\":\"Buy milk\",\"summary\":\"old title\",\"notes\":\"2 litres\","
        "\"priority\":1,\"completed\":true,\"completedDate\":1798459200000,"
        "\"dueDate\":1798545600000}")), r);
    EXPECT_EQ("Buy milk", r.TextOf(EasTagCode::Tasks_Subject));
    EXPECT_EQ("2 litres", r.TextOf(EasTagCode::AirSyncBase_Data));
    EXPECT_EQ("1", r.TextOf(EasTagCode::Tasks_Complete));
    EXPECT_EQ("2026-12-29T12:00:00.000Z", r.TextOf(EasTagCode::Tasks_UtcDueDate));
    EXPECT_TRUE(r.Has(EasTagCode::Tasks_DueDate));
    EXPECT_EQ("2026-12-28T12:00:00.000Z", r.TextOf(EasTagCode::Tasks_DateCompleted));
    EXPECT_EQ("2", r.TextOf(EasTagCode::Tasks_Importance));   // webOS 1 (high) -> EAS 2
}

TEST(EasPimEncoderTest, TaskFallsBackToSummaryAndSkipsMarkup)
{
    Recorder r;
    Encode(TaskEncoder(FromJson(
        "{\"summary\":\"Only summary\",\"notes\":\"<html><body>&nbsp;</body></html>\","
        "\"priority\":2,\"completed\":false}")), r);
    EXPECT_EQ("Only summary", r.TextOf(EasTagCode::Tasks_Subject));
    EXPECT_FALSE(r.Has(EasTagCode::AirSyncBase_Body));
    EXPECT_EQ("0", r.TextOf(EasTagCode::Tasks_Complete));
    EXPECT_FALSE(r.Has(EasTagCode::Tasks_DateCompleted));
}

TEST(EasPimEncoderTest, ContactFields)
{
    Recorder r;
    Encode(ContactEncoder(FromJson(
        "{\"name\":{\"givenName\":\"Ada\",\"familyName\":\"Lovelace\"},"
        "\"phoneNumbers\":[{\"value\":\"+31201234567\",\"type\":\"type_mobile\"},"
        "{\"value\":\"+31207654321\",\"type\":\"type_work\"}],"
        "\"emails\":[{\"value\":\"ada@example.com\",\"type\":\"type_work\"}],"
        "\"organizations\":[{\"name\":\"Analytical\",\"title\":\"Engineer\"}]}")), r);
    EXPECT_EQ("Ada", r.TextOf(EasTagCode::Contacts_FirstName));
    EXPECT_EQ("Lovelace", r.TextOf(EasTagCode::Contacts_LastName));
    EXPECT_EQ("+31201234567", r.TextOf(EasTagCode::Contacts_MobilePhoneNumber));
    EXPECT_EQ("+31207654321", r.TextOf(EasTagCode::Contacts_BusinessPhoneNumber));
    EXPECT_EQ("ada@example.com", r.TextOf(EasTagCode::Contacts_Email1Address));
    EXPECT_EQ("Analytical", r.TextOf(EasTagCode::Contacts_CompanyName));
    EXPECT_EQ("Engineer", r.TextOf(EasTagCode::Contacts_JobTitle));
}

TEST(EasPimEncoderTest, SupportedListsWhatTheEncoderWrites)
{
    // Every element the contact encoder can write must be in <Supported>, or
    // the server would treat it as unmanaged while we send it.
    Recorder supported;
    Encode(SupportedEncoder(), supported);
    ASSERT_TRUE(supported.Has(EasTagCode::AirSync_Supported));

    Recorder r;
    Encode(ContactEncoder(FromJson(
        "{\"name\":{\"givenName\":\"Ada\",\"familyName\":\"Lovelace\",\"middleName\":\"K\"},"
        "\"nickname\":\"Al\","
        "\"phoneNumbers\":[{\"value\":\"1\",\"type\":\"type_mobile\"},{\"value\":\"2\",\"type\":\"type_work\"},"
        "{\"value\":\"3\",\"type\":\"type_home\"}],"
        "\"emails\":[{\"value\":\"a@example.com\"},{\"value\":\"b@example.com\"}],"
        "\"addresses\":[{\"type\":\"type_home\",\"streetAddress\":\"1 Main St\",\"locality\":\"Town\","
        "\"postalCode\":\"1234\",\"country\":\"NL\"}],"
        "\"organizations\":[{\"name\":\"Analytical\",\"title\":\"Engineer\",\"department\":\"R&D\"}]}")), r);
    size_t contactElements = 0;
    for (size_t i = 0; i < r.m_order.size(); ++i) {
        const EasTagCode::EasTag tag = r.m_order[i];
        if ((tag >> 8) != 0x01) {
            continue;   // not the Contacts code page (ApplicationData, Body, ...)
        }
        ++contactElements;
        EXPECT_TRUE(supported.Has(tag)) << "element 0x" << std::hex << tag << " is not in <Supported>";
    }
    EXPECT_GE(contactElements, 10u);
}

namespace {

// The all-day conversions depend on the local time zone: pin it.
class EasPimLocalTimeTest : public ::testing::Test
{
protected:
    void SetUp()
    {
        const char* tz = getenv("TZ");
        m_hadTz = (tz != NULL);
        if (tz) m_tz = tz;
        setenv("TZ", "Europe/Amsterdam", 1);
        tzset();
    }
    void TearDown()
    {
        if (m_hadTz) setenv("TZ", m_tz.c_str(), 1); else unsetenv("TZ");
        tzset();
    }
    bool        m_hadTz;
    std::string m_tz;
};

std::string ReminderFor(const char* alarmJson)
{
    MojObject ev = FromJson(kEvent);
    MojObject alarm = FromJson(alarmJson);
    ev.put("alarm", alarm);
    Recorder r;
    Encode(EventEncoder(ev, 16.1, false), r);
    EXPECT_TRUE(r.Has(EasTagCode::Calendar_Reminder));
    return r.TextOf(EasTagCode::Calendar_Reminder);
}

std::string AlarmValueFor(int minutes)
{
    MojObject eas;
    eas.putInt("reminder", minutes);
    MojObject row;
    EasEventAdapter::ParseFromEas(eas, row);
    MojObject alarms, alarm, trigger;
    MojString value, valueType;
    bool found = false;
    if (!row.get("alarm", alarms) || !alarms.at(0, alarm) || !alarm.get("alarmTrigger", trigger)) {
        return "(none)";
    }
    trigger.get("valueType", valueType, found);
    EXPECT_STREQ("DURATION", valueType.data());
    trigger.get("value", value, found);
    return value.data();
}

}  // namespace

// The Calendar app stores an alarm as an ISO 8601 duration; EAS wants minutes.
TEST(EasPimEncoderTest, EventAlarmBecomesReminderMinutes)
{
    EXPECT_EQ("15", ReminderFor("[{\"action\":\"display\",\"alarmTrigger\":{\"valueType\":\"DURATION\",\"value\":\"-PT15M\"}}]"));
    EXPECT_EQ("60", ReminderFor("[{\"alarmTrigger\":{\"valueType\":\"DURATION\",\"value\":\"-PT1H\"}}]"));
    EXPECT_EQ("90", ReminderFor("[{\"alarmTrigger\":{\"valueType\":\"DURATION\",\"value\":\"-PT1H30M\"}}]"));
    EXPECT_EQ("1440", ReminderFor("[{\"alarmTrigger\":{\"valueType\":\"DURATION\",\"value\":\"-P1D\"}}]"));
    EXPECT_EQ("10080", ReminderFor("[{\"alarmTrigger\":{\"valueType\":\"DURATION\",\"value\":\"-P1W\"}}]"));
    EXPECT_EQ("0", ReminderFor("[{\"alarmTrigger\":{\"valueType\":\"DURATION\",\"value\":\"-PT0M\"}}]"));
    // Rows written by earlier builds of this service: seconds, negative = before.
    EXPECT_EQ("15", ReminderFor("[{\"action\":\"display\",\"alarmTrigger\":-900}]"));
}

// No alarm, or one EAS cannot express, is an empty Reminder: left out, the
// server gives a new event its default reminder.
TEST(EasPimEncoderTest, EventWithoutUsableAlarmSendsEmptyReminder)
{
    Recorder r;
    Encode(EventEncoder(FromJson(kEvent), 16.1, true), r);
    EXPECT_TRUE(r.Has(EasTagCode::Calendar_Reminder));
    EXPECT_EQ("", r.TextOf(EasTagCode::Calendar_Reminder));

    EXPECT_EQ("", ReminderFor("[]"));
    EXPECT_EQ("", ReminderFor("[{\"alarmTrigger\":{\"valueType\":\"DURATION\",\"value\":\"+PT5M\"}}]"));
    EXPECT_EQ("", ReminderFor("[{\"alarmTrigger\":{\"valueType\":\"DURATION\",\"value\":\"-P1H\"}}]"));
    EXPECT_EQ("", ReminderFor("[{\"alarmTrigger\":{\"valueType\":\"DURATION\",\"value\":\"-PTM\"}}]"));
    EXPECT_EQ("", ReminderFor("[{\"alarmTrigger\":{\"valueType\":\"DURATION\",\"value\":\"-PT15X\"}}]"));
    EXPECT_EQ("", ReminderFor("[{\"alarmTrigger\":{\"valueType\":\"DURATION\",\"value\":\"-P\"}}]"));
    EXPECT_EQ("", ReminderFor("[{\"alarmTrigger\":{\"valueType\":\"DURATION\",\"value\":\"-PT99999999999M\"}}]"));
    EXPECT_EQ("", ReminderFor("[{\"alarmTrigger\":{\"valueType\":\"DATETIME\"}}]"));
    EXPECT_EQ("", ReminderFor("[{\"alarmTrigger\":900}]"));
    EXPECT_EQ("", ReminderFor("[{\"action\":\"display\"}]"));
}

TEST(EasPimEncoderTest, ServerReminderBecomesAppAlarm)
{
    EXPECT_EQ("-PT15M", AlarmValueFor(15));
    EXPECT_EQ("-PT45M", AlarmValueFor(45));
    EXPECT_EQ("-PT1H", AlarmValueFor(60));
    EXPECT_EQ("-PT90M", AlarmValueFor(90));
    EXPECT_EQ("-P1D", AlarmValueFor(1440));
    EXPECT_EQ("-P1W", AlarmValueFor(10080));
    EXPECT_EQ("(none)", AlarmValueFor(0));
}

// A location the user removed has to be said: left out, the server keeps it.
TEST(EasPimEncoderTest, EventChangeClearsLocation)
{
    MojObject ev = FromJson(kEvent);
    ev.putString("location", "");

    Recorder change16;
    Encode(EventEncoder(ev, 16.1, false), change16);
    EXPECT_TRUE(change16.Has(EasTagCode::AirSyncBase_Location));
    EXPECT_FALSE(change16.Has(EasTagCode::AirSyncBase_DisplayName));

    Recorder change14;
    Encode(EventEncoder(ev, 14.1, false), change14);
    EXPECT_TRUE(change14.Has(EasTagCode::Calendar_Location));
    EXPECT_EQ("", change14.TextOf(EasTagCode::Calendar_Location));

    Recorder add16;
    Encode(EventEncoder(ev, 16.1, true), add16);
    EXPECT_FALSE(add16.Has(EasTagCode::AirSyncBase_Location));
    EXPECT_FALSE(add16.Has(EasTagCode::Calendar_Location));
}

// The app's all-day form (local midnight .. 23:59:59 of the last day) goes out
// as the local calendar dates.
TEST_F(EasPimLocalTimeTest, AllDayLocalDatesAreSent)
{
    // 2026-12-30 00:00:00 .. 23:59:59 Europe/Amsterdam
    MojObject one = FromJson("{\"_id\":\"a\",\"subject\":\"s\",\"allDay\":true,"
                             "\"dtstart\":1798585200000,\"dtend\":1798671599000}");
    Recorder r1;
    Encode(EventEncoder(one, 16.1, true), r1);
    EXPECT_EQ("20261230T000000Z", r1.TextOf(EasTagCode::Calendar_StartTime));
    EXPECT_EQ("20261231T000000Z", r1.TextOf(EasTagCode::Calendar_EndTime));

    // 2027-01-01 .. 2027-01-03, three days
    MojObject three = FromJson("{\"_id\":\"a\",\"subject\":\"s\",\"allDay\":true,"
                               "\"dtstart\":1798758000000,\"dtend\":1799017199000}");
    Recorder r3;
    Encode(EventEncoder(three, 16.1, true), r3);
    EXPECT_EQ("20270101T000000Z", r3.TextOf(EasTagCode::Calendar_StartTime));
    EXPECT_EQ("20270104T000000Z", r3.TextOf(EasTagCode::Calendar_EndTime));

    // A row still in the server's form (earlier builds stored it so) is sent as is.
    MojObject utc = FromJson("{\"_id\":\"a\",\"subject\":\"s\",\"allDay\":true,"
                             "\"dtstart\":1798761600000,\"dtend\":1799020800000}");
    Recorder ru;
    Encode(EventEncoder(utc, 16.1, false), ru);
    EXPECT_EQ("20270101T000000Z", ru.TextOf(EasTagCode::Calendar_StartTime));
    EXPECT_EQ("20270104T000000Z", ru.TextOf(EasTagCode::Calendar_EndTime));

    // Start and end on the same instant: still one whole day.
    MojObject zero = FromJson("{\"_id\":\"a\",\"subject\":\"s\",\"allDay\":true,"
                              "\"dtstart\":1798585200000,\"dtend\":1798585200000}");
    Recorder rz;
    Encode(EventEncoder(zero, 16.1, true), rz);
    EXPECT_EQ("20261230T000000Z", rz.TextOf(EasTagCode::Calendar_StartTime));
    EXPECT_EQ("20261231T000000Z", rz.TextOf(EasTagCode::Calendar_EndTime));
}

// ...and what the server sends for one comes back in the app's form.
TEST_F(EasPimLocalTimeTest, AllDayFromServerIsStoredInLocalForm)
{
    MojObject eas = FromJson("{\"startTime\":\"20270101T000000Z\",\"endTime\":\"20270104T000000Z\","
                             "\"allDayEvent\":true}");
    MojObject row;
    EasEventAdapter::ParseFromEas(eas, row);
    MojInt64 start = 0, end = 0;
    ASSERT_TRUE(row.get("dtstart", start));
    ASSERT_TRUE(row.get("dtend", end));
    EXPECT_EQ(MojInt64(1798758000000), start);
    EXPECT_EQ(MojInt64(1799017199000), end);

    // A timed item is left alone, as is an "all-day" one not on date bounds.
    MojObject timed = FromJson("{\"startTime\":\"20270101T000000Z\",\"endTime\":\"20270102T000000Z\","
                               "\"allDayEvent\":false}");
    MojObject timedRow;
    EasEventAdapter::ParseFromEas(timed, timedRow);
    ASSERT_TRUE(timedRow.get("dtstart", start));
    EXPECT_EQ(MojInt64(1798761600000), start);

    MojObject odd = FromJson("{\"startTime\":\"20261231T230000Z\",\"endTime\":\"20270101T230000Z\","
                             "\"allDayEvent\":true}");
    MojObject oddRow;
    EasEventAdapter::ParseFromEas(odd, oddRow);
    ASSERT_TRUE(oddRow.get("dtstart", start));
    EXPECT_EQ(MojInt64(1798758000000), start);
}

// Addresses carry the same "type_*" tokens as phone numbers and e-mails, and
// make the round trip.
TEST(EasPimEncoderTest, ContactAddressTypes)
{
    MojObject eas = FromJson("{\"homeAddressStreet\":\"Hoofdstraat 1\",\"homeAddressCity\":\"Utrecht\","
                             "\"businessAddressStreet\":\"Werklaan 3\",\"businessAddressCity\":\"Amsterdam\"}");
    MojObject row;
    EasContactAdapter::ParseFromEas(eas, row);
    MojObject addresses, home, work;
    ASSERT_TRUE(row.get("addresses", addresses));
    ASSERT_EQ(2u, addresses.size());
    ASSERT_TRUE(addresses.at(0, home));
    ASSERT_TRUE(addresses.at(1, work));
    MojString type;
    bool found = false;
    home.get("type", type, found);
    EXPECT_STREQ("type_home", type.data());
    work.get("type", type, found);
    EXPECT_STREQ("type_work", type.data());

    Recorder r;
    Encode(ContactEncoder(row), r);
    EXPECT_EQ("Hoofdstraat 1", r.TextOf(EasTagCode::Contacts_HomeStreet));
    EXPECT_EQ("Amsterdam", r.TextOf(EasTagCode::Contacts_BusinessCity));
}

namespace {

void SetZone(const char* tz)
{
    setenv("TZ", tz, 1);
    tzset();
}

// Both directions for one all-day row: what goes out, and what comes back.
void ExpectAllDayRoundTrip(MojInt64 dtstart, MojInt64 dtend, const char* start, const char* end)
{
    MojObject row;
    row.putString("_id", "a");
    row.putString("subject", "s");
    row.putBool("allDay", true);
    row.putInt("dtstart", dtstart);
    row.putInt("dtend", dtend);
    Recorder r;
    Encode(EventEncoder(row, 16.1, true), r);
    EXPECT_EQ(start, r.TextOf(EasTagCode::Calendar_StartTime));
    EXPECT_EQ(end, r.TextOf(EasTagCode::Calendar_EndTime));

    MojObject eas;
    eas.putString("startTime", start);
    eas.putString("endTime", end);
    eas.putBool("allDayEvent", true);
    MojObject back;
    EasEventAdapter::ParseFromEas(eas, back);
    MojInt64 s = 0, e = 0;
    ASSERT_TRUE(back.get("dtstart", s));
    ASSERT_TRUE(back.get("dtend", e));
    EXPECT_EQ(dtstart, s);
    EXPECT_EQ(dtend, e);
}

}  // namespace

// West of UTC the local day starts after the UTC date does; the days a clock
// change makes 23 or 25 hours long are still one day.
TEST_F(EasPimLocalTimeTest, AllDayInOtherZonesAndAcrossClockChanges)
{
    SetZone("America/New_York");
    ExpectAllDayRoundTrip(MojInt64(1798606800000), MojInt64(1798693199000), "20261230T000000Z", "20261231T000000Z");

    SetZone("Europe/Amsterdam");
    ExpectAllDayRoundTrip(MojInt64(1806188400000), MojInt64(1806271199000), "20270328T000000Z", "20270329T000000Z");
    ExpectAllDayRoundTrip(MojInt64(1824933600000), MojInt64(1825023599000), "20271031T000000Z", "20271101T000000Z");

    SetZone("Pacific/Kiritimati");   // UTC+14
    ExpectAllDayRoundTrip(MojInt64(1798538400000), MojInt64(1798624799000), "20261230T000000Z", "20261231T000000Z");
}

// The Contacts app keeps a contact's note in "note", a string.
TEST(EasPimEncoderTest, ContactNoteIsTheAppsProperty)
{
    Recorder r;
    Encode(ContactEncoder(FromJson("{\"name\":{\"givenName\":\"Ada\"},\"note\":\"met at the fair\"}")), r);
    EXPECT_EQ("met at the fair", r.TextOf(EasTagCode::AirSyncBase_Data));

    // what earlier builds stored still goes out
    Recorder old;
    Encode(ContactEncoder(FromJson("{\"name\":{\"givenName\":\"Ada\"},\"notes\":[{\"value\":\"old form\"}]}")), old);
    EXPECT_EQ("old form", old.TextOf(EasTagCode::AirSyncBase_Data));

    MojObject row;
    EasContactAdapter::ParseFromEas(FromJson("{\"firstName\":\"Ada\",\"body\":\"from the server\"}"), row);
    MojString note;
    bool found = false;
    ASSERT_EQ(MojErrNone, row.get("note", note, found));
    ASSERT_TRUE(found);
    EXPECT_STREQ("from the server", note.data());
    MojObject notes;
    EXPECT_FALSE(row.get("notes", notes));
}

// A second mobile, or a number of a type EAS has no element for, is kept in a
// spare element rather than dropped (the last mobile used to replace the first).
TEST(EasPimEncoderTest, ContactExtraPhoneNumbersAreKept)
{
    Recorder r;
    Encode(ContactEncoder(FromJson(
        "{\"name\":{\"givenName\":\"Ada\"},\"phoneNumbers\":["
        "{\"value\":\"+31600000001\",\"type\":\"type_mobile\"},"
        "{\"value\":\"+31600000002\",\"type\":\"type_mobile\"},"
        "{\"value\":\"\",\"type\":\"type_mobile\"},"
        "{\"value\":\"+31200000003\",\"type\":\"type_other\"},"
        "{\"value\":\"+31200000004\",\"type\":\"type_other\"}]}")), r);
    EXPECT_EQ("+31600000001", r.TextOf(EasTagCode::Contacts_MobilePhoneNumber));
    EXPECT_EQ("+31600000002", r.TextOf(EasTagCode::Contacts_CarPhoneNumber));
    EXPECT_EQ("+31200000003", r.TextOf(EasTagCode::Contacts_RadioPhoneNumber));
}

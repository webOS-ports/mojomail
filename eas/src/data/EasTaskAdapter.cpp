// @@@LICENSE
//
//      Copyright (c) 2024 Herman van Hazendonk <github.com@herrie.org>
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

#include "data/EasTaskAdapter.h"
#include "wbxml/WbxmlEncoder.h"
#include "wbxml/EasTagCode.h"
#include <cstdio>
#include <ctime>
#include <cstring>

const char* const EasTaskAdapter::EAS_TASK_KIND = "com.palm.task.eas:1";
const char* const EasTaskAdapter::SERVER_ID = "serverId";

EasTaskAdapter::EasTaskAdapter()
{
}

EasTaskAdapter::~EasTaskAdapter()
{
}

void EasTaskAdapter::ParseFromEas(const MojObject& easData, MojObject& dbObj)
{
    bool found;

    // Set kind
    dbObj.putString("_kind", EAS_TASK_KIND);

    // Server ID
    MojString serverId;
    if (easData.get("serverId", serverId, found) == MojErrNone && found) {
        dbObj.putString(SERVER_ID, serverId.data());
    }

    // Subject/title. The webOS Tasks app reads the title from "summary"; keep
    // "subject" too for compatibility with anything that looks there.
    MojString subject;
    if (easData.get("subject", subject, found) == MojErrNone && found) {
        dbObj.putString("summary", subject.data());
        dbObj.putString("subject", subject.data());
    }

    // Body/notes
    MojString body;
    if (easData.get("body", body, found) == MojErrNone && found) {
        dbObj.putString("notes", body.data());
    }

    // Due date
    MojString dueDate;
    if (easData.get("dueDate", dueDate, found) == MojErrNone && found) {
        MojInt64 ts = ParseEasDate(dueDate.data());
        dbObj.putInt("dueDate", ts);
    }

    // Start date
    MojString startDate;
    if (easData.get("startDate", startDate, found) == MojErrNone && found) {
        MojInt64 ts = ParseEasDate(startDate.data());
        dbObj.putInt("startDate", ts);
    }

    // Date completed
    MojString completedDate;
    if (easData.get("dateCompleted", completedDate, found) == MojErrNone && found) {
        MojInt64 ts = ParseEasDate(completedDate.data());
        dbObj.putInt("completedDate", ts);
    }

    // Importance (EAS: 0=low, 1=normal, 2=high). The com.palm.task:1 schema
    // requires an INTEGER priority with enum [1=High, 2=Normal, 3=Low]; writing
    // a string here fails schema validation (MojErr -985).
    MojInt64 importance = 1;
    if (easData.get("importance", importance)) {
        dbObj.putInt("priority", ConvertImportance(static_cast<int>(importance)));
    } else {
        dbObj.putInt("priority", 2);  // Normal — priority is a required property
    }

    // Complete status
    bool complete = false;
    if (easData.get("complete", complete)) {
        dbObj.putBool("completed", complete);
    }

    // Sensitivity (0=normal, 1=personal, 2=private, 3=confidential)
    MojInt64 sensitivity = 0;
    if (easData.get("sensitivity", sensitivity)) {
        const char* privacy = "public";
        switch (sensitivity) {
            case 1: privacy = "personal"; break;
            case 2: privacy = "private"; break;
            case 3: privacy = "confidential"; break;
        }
        dbObj.putString("privacy", privacy);
    }

    // Categories
    MojObject categories;
    if (easData.get("categories", categories)) {
        dbObj.put("categories", categories);
    }

    // Recurrence
    MojObject recurrence;
    if (easData.get("recurrence", recurrence)) {
        // Tasks can have recurrence too - similar to events
        // For now, just store the raw data
        dbObj.put("recurrence", recurrence);
    }

    // Reminder
    MojString reminderTime;
    if (easData.get("reminderTime", reminderTime, found) == MojErrNone && found) {
        MojInt64 ts = ParseEasDate(reminderTime.data());
        dbObj.putInt("reminderTime", ts);

        bool reminderSet = false;
        if (easData.get("reminderSet", reminderSet)) {
            dbObj.putBool("reminderSet", reminderSet);
        }
    }
}

void EasTaskAdapter::SerializeToEas(const MojObject& dbObj, MojObject& easData)
{
    bool found;

    // Server ID
    MojString serverId;
    if (dbObj.get(SERVER_ID, serverId, found) == MojErrNone && found) {
        easData.putString("serverId", serverId.data());
    }

    // Subject
    MojString subject;
    if (dbObj.get("subject", subject, found) == MojErrNone && found) {
        easData.putString("subject", subject.data());
    }

    // Notes
    MojString note;
    if (dbObj.get("notes", note, found) == MojErrNone && found) {
        easData.putString("body", note.data());
    }

    // Due date
    MojInt64 dueDate = 0;
    if (dbObj.get("dueDate", dueDate) && dueDate > 0) {
        easData.putString("dueDate", FormatEasDate(dueDate).c_str());
    }

    // Start date
    MojInt64 startDate = 0;
    if (dbObj.get("startDate", startDate) && startDate > 0) {
        easData.putString("startDate", FormatEasDate(startDate).c_str());
    }

    // Completed date
    MojInt64 completedDate = 0;
    if (dbObj.get("completedDate", completedDate) && completedDate > 0) {
        easData.putString("dateCompleted", FormatEasDate(completedDate).c_str());
    }

    // Priority (webOS integer enum: 1=High, 2=Normal, 3=Low)
    MojInt64 priority = 2;
    if (dbObj.get("priority", priority)) {
        easData.putInt("importance", ConvertPriority(static_cast<int>(priority)));
    }

    // Completed
    bool completed = false;
    if (dbObj.get("completed", completed)) {
        easData.putBool("complete", completed);
    }

    // Categories
    MojObject categories;
    if (dbObj.get("categories", categories)) {
        easData.put("categories", categories);
    }
}

MojInt64 EasTaskAdapter::ParseEasDate(const std::string& dateStr)
{
    struct tm tm = {};
    int msec = 0;

    // EAS dates are compact/basic ISO 8601 with no separators, yyyyMMddTHHmmss[.fff]Z
    // (per [MS-ASTASK]/[MS-ASCAL]); the width-limited conversions stop the fields
    // running together. Extended ISO and date-only stay as fallbacks.
    int parsed = sscanf(dateStr.c_str(), "%4d%2d%2dT%2d%2d%2d.%dZ",
                        &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                        &tm.tm_hour, &tm.tm_min, &tm.tm_sec, &msec);
    if (parsed < 6) {
        msec = 0;
        parsed = sscanf(dateStr.c_str(), "%4d%2d%2dT%2d%2d%2dZ",
                        &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                        &tm.tm_hour, &tm.tm_min, &tm.tm_sec);
    }
    if (parsed < 6) {
        msec = 0;
        parsed = sscanf(dateStr.c_str(), "%d-%d-%dT%d:%d:%d.%dZ",
                        &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                        &tm.tm_hour, &tm.tm_min, &tm.tm_sec, &msec);
    }
    if (parsed < 6) {
        msec = 0;
        parsed = sscanf(dateStr.c_str(), "%d-%d-%dT%d:%d:%dZ",
                        &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                        &tm.tm_hour, &tm.tm_min, &tm.tm_sec);
    }

    // Also try date-only forms (compact yyyyMMdd, then extended yyyy-MM-dd).
    if (parsed < 3) {
        parsed = sscanf(dateStr.c_str(), "%4d%2d%2d",
                        &tm.tm_year, &tm.tm_mon, &tm.tm_mday);
    }
    if (parsed < 3) {
        parsed = sscanf(dateStr.c_str(), "%d-%d-%d",
                        &tm.tm_year, &tm.tm_mon, &tm.tm_mday);
    }
    if (parsed == 3) {
        tm.tm_hour = 0;
        tm.tm_min = 0;
        tm.tm_sec = 0;
    }

    if (parsed >= 3) {
        tm.tm_year -= 1900;
        tm.tm_mon -= 1;
        time_t timestamp = timegm(&tm);
        return static_cast<MojInt64>(timestamp) * 1000 + msec;
    }

    return 0;
}

std::string EasTaskAdapter::FormatEasDate(MojInt64 timestamp)
{
    time_t secs = timestamp / 1000;
    int msec = timestamp % 1000;

    (void)msec;  // EAS DateTime is whole-second.

    struct tm tm;
    gmtime_r(&secs, &tm);

    // Compact/basic form Exchange expects, yyyyMMddTHHmmssZ.
    char buf[96];
    snprintf(buf, sizeof(buf), "%04d%02d%02dT%02d%02d%02dZ",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);

    return buf;
}

// EAS importance (0=low, 1=normal, 2=high) -> webOS task priority (1=High,
// 2=Normal, 3=Low).
int EasTaskAdapter::ConvertImportance(int importance)
{
    switch (importance) {
        case 0: return 3;  // low  -> Low
        case 2: return 1;  // high -> High
        default: return 2; // normal -> Normal
    }
}

// webOS task priority (1=High, 2=Normal, 3=Low) -> EAS importance (0=low,
// 1=normal, 2=high).
int EasTaskAdapter::ConvertPriority(int priority)
{
    switch (priority) {
        case 1: return 2;  // High -> high
        case 3: return 0;  // Low  -> low
        default: return 1; // Normal -> normal
    }
}

namespace {

// [MS-ASTASK] dates use the extended ISO 8601 form (yyyy-MM-ddTHH:mm:ss.fffZ),
// unlike the Calendar class's compact form. Each date travels twice: the UTC
// instant (Utc*Date) and the same instant as local wall-clock time (*Date).
std::string FormatTaskDate(MojInt64 timestampMs, bool localTime)
{
    time_t secs = static_cast<time_t>(timestampMs / 1000);
    struct tm tm;
    if (localTime) {
        localtime_r(&secs, &tm);
    } else {
        gmtime_r(&secs, &tm);
    }

    char buf[96];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.000Z",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

}  // namespace

namespace {

// A note stored by an earlier build that asked the server for HTML bodies. It
// is markup, not what the user typed, and must not be uploaded as plain text.
bool IsMarkup(const MojString& text)
{
    const char* p = text.data();
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        ++p;
    }
    return *p == '<';
}

}  // namespace

void EasTaskAdapter::EncodeToWbxml(const MojObject& dbObj, WbxmlEncoder& encoder)
{
    bool found = false;

    // Note text travels as an AirSyncBase Body (plain text) in protocol 12.0+.
    MojString note;
    if (dbObj.get("notes", note, found) == MojErrNone && found && !note.empty() &&
        !IsMarkup(note)) {
        encoder.StartTag(EasTagCode::AirSyncBase_Body);
        encoder.TextInt(EasTagCode::AirSyncBase_Type, 1);
        encoder.Text(EasTagCode::AirSyncBase_Data, note.data());
        encoder.EndTag(EasTagCode::AirSyncBase_Body);
    }

    // The Tasks app edits "subject"; "summary" is a copy ParseFromEas also keeps.
    MojString title;
    if (dbObj.get("subject", title, found) != MojErrNone || !found || title.empty()) {
        found = false;
        if (dbObj.get("summary", title, found) != MojErrNone || !found) {
            title.clear();
        }
    }
    if (!title.empty()) {
        encoder.Text(EasTagCode::Tasks_Subject, title.data());
    }

    // Priority (webOS integer enum: 1=High, 2=Normal, 3=Low)
    MojInt64 priority = 2;
    dbObj.get("priority", priority);
    encoder.TextInt(EasTagCode::Tasks_Importance, ConvertPriority(static_cast<int>(priority)));

    MojInt64 startDate = 0;
    if (dbObj.get("startDate", startDate) && startDate > 0) {
        encoder.Text(EasTagCode::Tasks_UtcStartDate, FormatTaskDate(startDate, false));
        encoder.Text(EasTagCode::Tasks_StartDate, FormatTaskDate(startDate, true));
    }

    MojInt64 dueDate = 0;
    if (dbObj.get("dueDate", dueDate) && dueDate > 0) {
        encoder.Text(EasTagCode::Tasks_UtcDueDate, FormatTaskDate(dueDate, false));
        encoder.Text(EasTagCode::Tasks_DueDate, FormatTaskDate(dueDate, true));
    }

    // Complete is required; DateCompleted is required whenever Complete is 1.
    bool completed = false;
    dbObj.get("completed", completed);
    encoder.TextInt(EasTagCode::Tasks_Complete, completed ? 1 : 0);
    if (completed) {
        MojInt64 completedDate = 0;
        if (!dbObj.get("completedDate", completedDate) || completedDate <= 0) {
            completedDate = static_cast<MojInt64>(time(NULL)) * 1000;
        }
        encoder.Text(EasTagCode::Tasks_DateCompleted, FormatTaskDate(completedDate, false));
    }

    MojObject categories;
    if (dbObj.get("categories", categories) && categories.type() == MojObject::TypeArray &&
        categories.size() > 0) {
        encoder.StartTag(EasTagCode::Tasks_Categories);
        for (MojObject::ConstArrayIterator it = categories.arrayBegin();
             it != categories.arrayEnd(); ++it) {
            if (it->type() != MojObject::TypeString) {
                continue;
            }
            MojString category;
            if (it->stringValue(category) == MojErrNone && !category.empty()) {
                encoder.Text(EasTagCode::Tasks_Category, category.data());
            }
        }
        encoder.EndTag(EasTagCode::Tasks_Categories);
    }
}

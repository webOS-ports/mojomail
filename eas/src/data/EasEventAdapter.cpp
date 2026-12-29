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

#include "data/EasEventAdapter.h"
#include "wbxml/WbxmlEncoder.h"
#include "wbxml/EasTagCode.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cstring>

const char* const EasEventAdapter::EAS_EVENT_KIND = "com.palm.calendarevent.eas:1";
const char* const EasEventAdapter::SERVER_ID = "serverId";
const char* const EasEventAdapter::NOTE_SUM = "easNoteSum";

EasEventAdapter::EasEventAdapter()
{
}

EasEventAdapter::~EasEventAdapter()
{
}

namespace {

const MojInt64 kDayMs = static_cast<MojInt64>(24) * 60 * 60 * 1000;

bool IsUtcMidnight(MojInt64 ms)
{
    return ms > 0 && ms % kDayMs == 0;
}

// Local midnight, in ms, of the calendar date that ms falls on in UTC.
MojInt64 LocalMidnightOfUtcDate(MojInt64 ms)
{
    time_t secs = static_cast<time_t>(ms / 1000);
    struct tm utc;
    gmtime_r(&secs, &utc);
    struct tm local = {};
    local.tm_year = utc.tm_year;
    local.tm_mon = utc.tm_mon;
    local.tm_mday = utc.tm_mday;
    local.tm_isdst = -1;
    return static_cast<MojInt64>(mktime(&local)) * 1000;
}

// Minutes before the start that an alarm of a calendar event fires, or -1.
// alarmTrigger is {valueType:"DURATION", value:"-PT15M"} as the Calendar app
// writes it (also "-PT1H", "-P1D", "-PT1H30M"), or a number of seconds
// (negative = before) in rows stored by earlier builds of this service.
int AlarmMinutesBefore(const MojObject& alarm)
{
    MojObject trigger;
    if (!alarm.get("alarmTrigger", trigger)) {
        return -1;
    }
    if (trigger.type() == MojObject::TypeInt) {
        const MojInt64 seconds = trigger.intValue();
        return seconds <= 0 ? static_cast<int>(-seconds / 60) : -1;
    }

    MojString value;
    bool found = false;
    if (trigger.type() != MojObject::TypeObject ||
        trigger.get("value", value, found) != MojErrNone || !found) {
        return -1;
    }
    const char* p = value.data();
    if (*p == '+') {
        return -1;                      // after the start: EAS cannot say that
    }
    if (*p == '-') {
        ++p;
    }
    if (*p != 'P') {
        return -1;
    }
    ++p;
    long minutes = 0;
    bool inTime = false;
    bool any = false;
    while (*p) {
        if (*p == 'T') {
            inTime = true;
            ++p;
            continue;
        }
        if (*p < '0' || *p > '9') {
            return -1;
        }
        long n = 0;
        while (*p >= '0' && *p <= '9') {
            if (n > 100000) {
                return -1;
            }
            n = n * 10 + (*p - '0');
            ++p;
        }
        switch (*p) {
            case 'W': minutes += n * 7 * 24 * 60; break;
            case 'D': minutes += n * 24 * 60; break;
            case 'H': if (!inTime) return -1; minutes += n * 60; break;
            case 'M': if (!inTime) return -1; minutes += n; break;
            case 'S': if (!inTime) return -1; minutes += n / 60; break;
            default: return -1;
        }
        any = true;
        ++p;
    }
    if (!any || minutes > 60L * 24 * 366) {
        return -1;
    }
    return static_cast<int>(minutes);
}

bool IsSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

char Lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

// A body that is an HTML document or fragment: it opens with a tag and closes
// one somewhere. "<https://example.org> see this" is plain text.
bool IsHtmlBody(const std::string& text)
{
    size_t i = 0;
    while (i < text.size() && IsSpace(text[i])) {
        ++i;
    }
    if (i + 1 >= text.size() || text[i] != '<') {
        return false;
    }
    const char next = Lower(text[i + 1]);
    if (next != '!' && (next < 'a' || next > 'z')) {
        return false;
    }
    return text.find("</", i) != std::string::npos;
}

void AppendUtf8(std::string& out, unsigned long cp)
{
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        return;
    }
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

struct NamedEntity
{
    const char*   name;
    unsigned long codePoint;
};

const NamedEntity kEntities[] = {
    { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' },
    { "nbsp", ' ' }, { "ndash", 0x2013 }, { "mdash", 0x2014 }, { "hellip", 0x2026 },
    { "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "ldquo", 0x201C }, { "rdquo", 0x201D },
    { "bull", 0x2022 }, { "middot", 0xB7 }, { "copy", 0xA9 }, { "reg", 0xAE },
    { "trade", 0x2122 }, { "euro", 0x20AC }, { "pound", 0xA3 }, { "deg", 0xB0 },
    { "laquo", 0xAB }, { "raquo", 0xBB }
};

// Decodes the character reference that starts at text[pos] ('&') into out and
// returns the position after it; one it does not know stays as it is written.
size_t DecodeEntity(const std::string& text, size_t pos, std::string& out)
{
    const size_t semi = text.find(';', pos);
    if (semi == std::string::npos || semi - pos < 2 || semi - pos > 10) {
        out += '&';
        return pos + 1;
    }
    const std::string name = text.substr(pos + 1, semi - pos - 1);
    if (name[0] == '#') {
        const bool hex = name.size() > 1 && (name[1] == 'x' || name[1] == 'X');
        const char* digits = name.c_str() + (hex ? 2 : 1);
        char* end = NULL;
        const unsigned long cp = strtoul(digits, &end, hex ? 16 : 10);
        if (*digits == '\0' || *end != '\0') {
            out += '&';
            return pos + 1;
        }
        // A no-break space is a space in a plain-text note.
        AppendUtf8(out, cp == 0xA0 ? ' ' : cp);
        return semi + 1;
    }
    for (size_t i = 0; i < sizeof(kEntities) / sizeof(kEntities[0]); ++i) {
        if (name == kEntities[i].name) {
            AppendUtf8(out, kEntities[i].codePoint);
            return semi + 1;
        }
    }
    out += '&';
    return pos + 1;
}

std::string DecodeEntities(const std::string& text)
{
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '&') {
            i = DecodeEntity(text, i, out);
        } else {
            out += text[i++];
        }
    }
    return out;
}

// The position of the '>' that closes the tag opening at text[pos], which may
// have a '>' inside a quoted attribute; npos when the tag is never closed.
size_t TagEnd(const std::string& text, size_t pos)
{
    char quote = '\0';
    for (size_t i = pos + 1; i < text.size(); ++i) {
        const char c = text[i];
        if (quote) {
            if (c == quote) {
                quote = '\0';
            }
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            return i;
        }
    }
    return std::string::npos;
}

// The value of an attribute of a tag ("a href=... title=..."), entities decoded.
std::string AttributeValue(const std::string& tag, const std::string& name)
{
    const size_t nameLen = name.size();
    size_t i = 0;
    while (i < tag.size() && !IsSpace(tag[i])) {          // the tag's name
        ++i;
    }
    while (i < tag.size()) {
        while (i < tag.size() && IsSpace(tag[i])) {
            ++i;
        }
        const size_t start = i;
        while (i < tag.size() && !IsSpace(tag[i]) && tag[i] != '=') {
            ++i;
        }
        if (i == start) {
            ++i;                                           // a "=" with no name before it
            continue;
        }
        bool match = (i - start == nameLen);
        for (size_t k = 0; match && k < nameLen; ++k) {
            match = (Lower(tag[start + k]) == name[k]);
        }
        while (i < tag.size() && IsSpace(tag[i])) {
            ++i;
        }
        if (i >= tag.size() || tag[i] != '=') {
            continue;                                      // an attribute without a value; the next one follows
        }
        ++i;
        while (i < tag.size() && IsSpace(tag[i])) {
            ++i;
        }
        size_t valueStart = i;
        size_t valueEnd;
        if (i < tag.size() && (tag[i] == '"' || tag[i] == '\'')) {
            valueStart = i + 1;
            valueEnd = tag.find(tag[i], valueStart);
            if (valueEnd == std::string::npos) {
                valueEnd = tag.size();
            }
            i = std::min(valueEnd + 1, tag.size());     // past the closing quote
        } else {
            while (i < tag.size() && !IsSpace(tag[i])) {
                ++i;
            }
            valueEnd = i;
        }
        if (match) {
            return DecodeEntities(tag.substr(valueStart, valueEnd - valueStart));
        }
    }
    return std::string();
}

bool IsOneOf(const std::string& name, const char* const* list, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        if (name == list[i]) {
            return true;
        }
    }
    return false;
}

// Elements whose content is not text of the document.
const char* const kSkippedElements[] = { "head", "style", "script", "title" };
// Elements that start and end on a line of their own.
const char* const kBlockElements[] = {
    "p", "div", "tr", "li", "ul", "ol", "table", "blockquote", "hr", "pre",
    "h1", "h2", "h3", "h4", "h5", "h6"
};

// Ends the line being written. A line that holds nothing but a no-break space
// (the only way a space gets to the start of one) is an empty line that was
// meant: "<p>&nbsp;</p>".
void EndLine(std::string& out)
{
    bool spaces = false;
    while (!out.empty() && out[out.size() - 1] == ' ') {
        out.erase(out.size() - 1);
        spaces = true;
    }
    if (out.empty() ? spaces : (out[out.size() - 1] != '\n' || spaces)) {
        out += '\n';
    }
}

std::string Trimmed(const std::string& text)
{
    size_t start = 0;
    size_t end = text.size();
    while (start < end && IsSpace(text[start])) {
        ++start;
    }
    while (end > start && IsSpace(text[end - 1])) {
        --end;
    }
    return text.substr(start, end - start);
}

}  // namespace

std::string EasEventAdapter::HtmlToText(const std::string& html)
{
    std::string out;
    bool space = false;             // white space seen since the last character
    std::string href;               // of the <a> that is open
    size_t anchorStart = 0;
    bool inAnchor = false;

    size_t i = 0;
    while (i < html.size()) {
        const char c = html[i];
        if (c == '<' && html.compare(i, 4, "<!--") == 0) {
            const size_t close = html.find("-->", i + 4);
            i = (close == std::string::npos) ? html.size() : close + 3;
            continue;
        }
        const size_t tagEnd = (c == '<') ? TagEnd(html, i) : std::string::npos;
        if (c == '<' && tagEnd != std::string::npos &&
            (html[i + 1] == '/' || html[i + 1] == '!' || html[i + 1] == '?' ||
             (Lower(html[i + 1]) >= 'a' && Lower(html[i + 1]) <= 'z'))) {
            const bool closing = (html[i + 1] == '/');
            const std::string tag = html.substr(i + (closing ? 2 : 1), tagEnd - i - (closing ? 2 : 1));
            std::string name;
            for (size_t k = 0; k < tag.size() && !IsSpace(tag[k]) && tag[k] != '/'; ++k) {
                name += Lower(tag[k]);
            }
            i = tagEnd + 1;

            if (!closing && IsOneOf(name, kSkippedElements,
                                    sizeof(kSkippedElements) / sizeof(kSkippedElements[0]))) {
                // Skip to the element's end tag; one that never closes ends the text.
                size_t close = i;
                for (;;) {
                    close = html.find("</", close);
                    if (close == std::string::npos) {
                        break;
                    }
                    bool same = (close + 2 + name.size() <= html.size());
                    for (size_t k = 0; same && k < name.size(); ++k) {
                        same = (Lower(html[close + 2 + k]) == name[k]);
                    }
                    if (same) {
                        break;
                    }
                    close += 2;
                }
                const size_t end = (close == std::string::npos) ? std::string::npos
                                                                 : html.find('>', close);
                i = (end == std::string::npos) ? html.size() : end + 1;
            } else if (name == "br") {
                while (!out.empty() && out[out.size() - 1] == ' ') {
                    out.erase(out.size() - 1);
                }
                out += '\n';
                space = false;
            } else if (IsOneOf(name, kBlockElements,
                               sizeof(kBlockElements) / sizeof(kBlockElements[0]))) {
                EndLine(out);
                space = false;
            } else if (name == "td" || name == "th") {
                if (closing) {
                    space = true;
                }
            } else if (name == "a") {
                if (!closing) {
                    href = AttributeValue(tag, "href");
                    inAnchor = true;
                    if (space && !out.empty() && out[out.size() - 1] != '\n') {
                        out += ' ';
                    }
                    space = false;
                    anchorStart = out.size();
                } else if (inAnchor) {
                    inAnchor = false;
                    // The form of Exchange's own conversion to text: Label<url>,
                    // and the address alone where it is its own label.
                    const std::string label = Trimmed(out.substr(std::min(anchorStart, out.size())));
                    if (!href.empty() && href[0] != '#' && label != href) {
                        if (label.empty()) {
                            out += href;
                        } else {
                            out += '<';
                            out += href;
                            out += '>';
                        }
                    }
                    href.clear();
                }
            } else if (name == "img" && !closing) {
                const std::string alt = Trimmed(AttributeValue(tag, "alt"));
                if (!alt.empty()) {
                    if (space && !out.empty() && out[out.size() - 1] != '\n') {
                        out += ' ';
                    }
                    space = false;
                    out += '[';
                    out += alt;
                    out += ']';
                }
            }
            continue;
        }
        if (IsSpace(c)) {
            space = true;
            ++i;
            continue;
        }
        std::string piece;
        if (c == '&') {
            i = DecodeEntity(html, i, piece);
        } else {
            piece += c;
            ++i;
        }
        if (piece == " ") {             // &nbsp;
            space = true;
            if (out.empty() || out[out.size() - 1] == '\n') {
                out += ' ';             // keeps an otherwise empty paragraph as a blank line
                space = false;
            }
            continue;
        }
        if (space && !out.empty() && out[out.size() - 1] != '\n' && out[out.size() - 1] != ' ') {
            out += ' ';
        }
        space = false;
        out += piece;
    }

    // No spaces at the end of a line, at most one empty line in a row, none
    // at either end.
    std::string tidy;
    size_t newlines = 0;
    for (size_t k = 0; k < out.size(); ++k) {
        if (out[k] == '\n') {
            while (!tidy.empty() && tidy[tidy.size() - 1] == ' ') {
                tidy.erase(tidy.size() - 1);
            }
            if (++newlines <= 2 && !tidy.empty()) {
                tidy += '\n';
            }
        } else {
            if (out[k] != ' ') {
                newlines = 0;
            }
            tidy += out[k];
        }
    }
    return Trimmed(tidy);
}

std::string EasEventAdapter::NoteSum(const std::string& note)
{
    // FNV-1a, 64 bit, over the note with every run of white space as one
    // space and none at either end. The Calendar app's editor hands a note back
    // through a rich text field whenever the event is edited, which leaves the
    // words alone but not the line ends and the spacing.
    unsigned long long hash = 14695981039346656037ULL;
    bool space = false;
    bool any = false;
    for (size_t i = 0; i < note.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(note[i]);
        const bool nbsp = (c == 0xC2 && i + 1 < note.size() &&
                           static_cast<unsigned char>(note[i + 1]) == 0xA0);
        if (nbsp) {
            ++i;
        }
        if (nbsp || IsSpace(static_cast<char>(c))) {
            space = true;
            continue;
        }
        if (space && any) {
            hash ^= static_cast<unsigned char>(' ');
            hash *= 1099511628211ULL;
        }
        space = false;
        any = true;
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    char buf[17];
    snprintf(buf, sizeof(buf), "%016llx", hash);
    return buf;
}

void EasEventAdapter::ParseFromEas(const MojObject& easData, MojObject& dbObj)
{
    bool found;

    // Set kind
    dbObj.putString("_kind", EAS_EVENT_KIND);

    // Server ID
    MojString serverId;
    if (easData.get("serverId", serverId, found) == MojErrNone && found) {
        dbObj.putString(SERVER_ID, serverId.data());
    }

    // Subject/summary
    MojString subject;
    if (easData.get("subject", subject, found) == MojErrNone && found) {
        dbObj.putString("subject", subject.data());
    }

    // Location
    MojString location;
    if (easData.get("location", location, found) == MojErrNone && found) {
        dbObj.putString("location", location.data());
    }

    // Start time
    MojString startTime;
    if (easData.get("startTime", startTime, found) == MojErrNone && found) {
        int64_t ts = ParseEasDate(startTime.data());
        dbObj.putInt("dtstart", ts);
    }

    // End time
    MojString endTime;
    if (easData.get("endTime", endTime, found) == MojErrNone && found) {
        int64_t ts = ParseEasDate(endTime.data());
        dbObj.putInt("dtend", ts);
    }

    // All day event
    bool allDay = false;
    if (easData.get("allDayEvent", allDay)) {
        dbObj.putBool("allDay", allDay);
    }

    // The server gives an all-day item as dates: midnight UTC of the first day
    // to midnight UTC after the last. The Calendar app stores one as local
    // midnight to 23:59:59 local time of the last day (EditView.changeAllDay),
    // and a row left in the server's form shows on the wrong days away from UTC.
    MojInt64 dayStart = 0;
    MojInt64 dayEnd = 0;
    if (allDay && dbObj.get("dtstart", dayStart) && dbObj.get("dtend", dayEnd) &&
        IsUtcMidnight(dayStart) && IsUtcMidnight(dayEnd)) {
        const MojInt64 localStart = LocalMidnightOfUtcDate(dayStart);
        MojInt64 localEnd = LocalMidnightOfUtcDate(dayEnd) - 1000;
        if (localEnd <= localStart) {
            localEnd = LocalMidnightOfUtcDate(dayStart + kDayMs) - 1000;
        }
        dbObj.putInt("dtstart", localStart);
        dbObj.putInt("dtend", localEnd);
    }

    // Busy status (0=free, 1=tentative, 2=busy, 3=outOfOffice)
    MojInt64 busyStatus = 2;
    if (easData.get("busyStatus", busyStatus)) {
        dbObj.putString("showTime", ConvertBusyStatus(busyStatus).c_str());
    }

    // Sensitivity (0=normal, 1=personal, 2=private, 3=confidential)
    MojInt64 sensitivity = 0;
    if (easData.get("sensitivity", sensitivity)) {
        dbObj.putString("privacy", ConvertSensitivity(sensitivity).c_str());
    }

    // Description/notes
    // The apps show and edit a note as plain text. Plain text is what the Sync
    // asks for, but a body can still arrive as HTML.
    MojString body;
    if (easData.get("body", body, found) == MojErrNone && found) {
        std::string note(body.data(), body.length());
        MojInt64 bodyType = 1;
        easData.get("bodyType", bodyType);
        if (bodyType == 2 || IsHtmlBody(note)) {
            note = HtmlToText(note);
        }
        dbObj.putString("note", note.c_str());
        // What the server has, so that EncodeToWbxml() can tell a note that was
        // edited here from one that only came down.
        dbObj.putString(NOTE_SUM, NoteSum(note).c_str());
    }

    // Organizer
    MojString organizerEmail, organizerName;
    if (easData.get("organizerEmail", organizerEmail, found) == MojErrNone && found) {
        MojObject organizer;
        organizer.putString("email", organizerEmail.data());
        if (easData.get("organizerName", organizerName, found) == MojErrNone && found) {
            organizer.putString("commonName", organizerName.data());
        }
        dbObj.put("organizer", organizer);
    }

    // UID (for iCal compatibility)
    MojString uid;
    if (easData.get("uid", uid, found) == MojErrNone && found) {
        dbObj.putString("icalUid", uid.data());
    }

    // Reminder (in minutes before event)
    MojInt64 reminder = 0;
    if (easData.get("reminder", reminder) && reminder >= 0) {
        // The Calendar app's form: an ISO 8601 duration before the start.
        // Whole days and hours are written the way the app's own choices are
        // ("-P1D", "-PT1H"), or its editor shows them as a custom value.
        char duration[32];
        const MojInt64 day = 1440;      // minutes
        const MojInt64 week = 7 * day;
        if (reminder == 0) {
            snprintf(duration, sizeof(duration), "-PT0M");     // "At start time"
        } else if (reminder % week == 0) {
            snprintf(duration, sizeof(duration), "-P%lldW", static_cast<long long>(reminder / week));
        } else if (reminder % day == 0) {
            snprintf(duration, sizeof(duration), "-P%lldD", static_cast<long long>(reminder / day));
        } else if (reminder % 60 == 0) {
            snprintf(duration, sizeof(duration), "-PT%lldH", static_cast<long long>(reminder / 60));
        } else {
            snprintf(duration, sizeof(duration), "-PT%lldM", static_cast<long long>(reminder));
        }
        MojObject trigger;
        trigger.putString("valueType", "DURATION");
        trigger.putString("value", duration);
        MojObject alarm;
        alarm.putString("action", "display");
        alarm.put("alarmTrigger", trigger);
        MojObject alarms;
        alarms.push(alarm);
        dbObj.put("alarm", alarms);
    }

    // Recurrence
    MojObject recurrence;
    if (easData.get("recurrence", recurrence)) {
        MojObject rrule;
        ParseRecurrence(recurrence, rrule);
        if (!rrule.empty()) {
            dbObj.put("rrule", rrule);
        }
    }

    // Attendees
    MojObject attendees;
    if (easData.get("attendees", attendees)) {
        MojObject parsedAttendees;
        ParseAttendees(attendees, parsedAttendees);
        if (parsedAttendees.size() > 0) {
            dbObj.put("attendees", parsedAttendees);
        }
    }

    // Categories
    MojObject categories;
    if (easData.get("categories", categories)) {
        dbObj.put("categories", categories);
    }
}

void EasEventAdapter::SerializeToEas(const MojObject& dbObj, MojObject& easData)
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

    // Location
    MojString location;
    if (dbObj.get("location", location, found) == MojErrNone && found) {
        easData.putString("location", location.data());
    }

    // Start time
    MojInt64 dtstart = 0;
    if (dbObj.get("dtstart", dtstart)) {
        easData.putString("startTime", FormatEasDate(dtstart).c_str());
    }

    // End time
    MojInt64 dtend = 0;
    if (dbObj.get("dtend", dtend)) {
        easData.putString("endTime", FormatEasDate(dtend).c_str());
    }

    // All day
    bool allDay = false;
    if (dbObj.get("allDay", allDay)) {
        easData.putBool("allDayEvent", allDay);
    }

    // Description
    MojString note;
    if (dbObj.get("note", note, found) == MojErrNone && found) {
        easData.putString("body", note.data());
    }
}

void EasEventAdapter::ParseRecurrence(const MojObject& easData, MojObject& rrule)
{
    bool found;

    // Recurrence type (0=daily, 1=weekly, 2=monthly, 3=monthlyNth, 5=yearly, 6=yearlyNth)
    MojInt64 type = 0;
    if (!easData.get("type", type)) {
        return;
    }

    switch (type) {
        case 0:
            rrule.putString("freq", "DAILY");
            break;
        case 1:
            rrule.putString("freq", "WEEKLY");
            break;
        case 2:
        case 3:
            rrule.putString("freq", "MONTHLY");
            break;
        case 5:
        case 6:
            rrule.putString("freq", "YEARLY");
            break;
        default:
            return;
    }

    // Interval
    MojInt64 interval = 1;
    if (easData.get("interval", interval) && interval > 1) {
        rrule.putInt("interval", interval);
    }

    // Occurrences
    MojInt64 occurrences = 0;
    if (easData.get("occurrences", occurrences) && occurrences > 0) {
        rrule.putInt("count", occurrences);
    }

    // Until date - MojString uses found parameter
    MojString until;
    bool foundUntil = false;
    if (easData.get("until", until, foundUntil) == MojErrNone && foundUntil) {
        rrule.putString("until", until.data());
    }

    // Day of week (bitmask: 1=Su, 2=Mo, 4=Tu, 8=We, 16=Th, 32=Fr, 64=Sa)
    MojInt64 dayOfWeek = 0;
    if (easData.get("dayOfWeek", dayOfWeek) && dayOfWeek > 0) {
        MojObject days;
        MojString dayStr;
        if (dayOfWeek & 1) { dayStr.assign("SU"); days.push(dayStr); }
        if (dayOfWeek & 2) { dayStr.assign("MO"); days.push(dayStr); }
        if (dayOfWeek & 4) { dayStr.assign("TU"); days.push(dayStr); }
        if (dayOfWeek & 8) { dayStr.assign("WE"); days.push(dayStr); }
        if (dayOfWeek & 16) { dayStr.assign("TH"); days.push(dayStr); }
        if (dayOfWeek & 32) { dayStr.assign("FR"); days.push(dayStr); }
        if (dayOfWeek & 64) { dayStr.assign("SA"); days.push(dayStr); }
        rrule.put("byday", days);
    }

    // Day of month
    MojInt64 dayOfMonth = 0;
    if (easData.get("dayOfMonth", dayOfMonth) && dayOfMonth > 0) {
        MojObject days;
        days.push(dayOfMonth);
        rrule.put("bymonthday", days);
    }

    // Month of year
    MojInt64 monthOfYear = 0;
    if (easData.get("monthOfYear", monthOfYear) && monthOfYear > 0) {
        MojObject months;
        months.push(monthOfYear);
        rrule.put("bymonth", months);
    }
}

void EasEventAdapter::ParseAttendees(const MojObject& easData, MojObject& attendees)
{
    MojObject::ConstArrayIterator it = easData.arrayBegin();

    for (; it != easData.arrayEnd(); ++it) {
        bool found;
        MojObject attendee;

        MojString email;
        if (it->get("email", email, found) == MojErrNone && found) {
            attendee.putString("email", email.data());
        }

        MojString name;
        if (it->get("name", name, found) == MojErrNone && found) {
            attendee.putString("commonName", name.data());
        }

        // Attendee type (1=required, 2=optional, 3=resource) - MojInt64 returns bool directly
        MojInt64 type = 1;
        if (it->get("attendeeType", type)) {
            switch (type) {
                case 1: attendee.putString("role", "REQ-PARTICIPANT"); break;
                case 2: attendee.putString("role", "OPT-PARTICIPANT"); break;
                case 3: attendee.putString("cutype", "RESOURCE"); break;
            }
        }

        // Attendee status (0=response unknown, 2=tentative, 3=accept, 4=decline, 5=not responded)
        MojInt64 status = 0;
        if (it->get("attendeeStatus", status)) {
            switch (status) {
                case 2: attendee.putString("participationStatus", "TENTATIVE"); break;
                case 3: attendee.putString("participationStatus", "ACCEPTED"); break;
                case 4: attendee.putString("participationStatus", "DECLINED"); break;
                default: attendee.putString("participationStatus", "NEEDS-ACTION"); break;
            }
        }

        attendees.push(attendee);
    }
}

int64_t EasEventAdapter::ParseEasDate(const std::string& dateStr)
{
    struct tm tm = {};
    int msec = 0;

    // EAS dates use the compact/basic ISO 8601 form with no separators,
    // yyyyMMddTHHmmss[.fff]Z (e.g. 20261225T090000Z), per [MS-ASCAL] 2.2.2.9
    // and the DateTime data type. The width-limited conversions ("%4d%2d%2d")
    // keep the fields from running together. This is the format Exchange
    // actually sends; the extended form below is only a defensive fallback.
    int parsed = sscanf(dateStr.c_str(), "%4d%2d%2dT%2d%2d%2d.%dZ",
                        &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                        &tm.tm_hour, &tm.tm_min, &tm.tm_sec, &msec);
    if (parsed < 6) {
        msec = 0;
        parsed = sscanf(dateStr.c_str(), "%4d%2d%2dT%2d%2d%2dZ",
                        &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                        &tm.tm_hour, &tm.tm_min, &tm.tm_sec);
    }

    // Fallback: extended ISO 8601 (yyyy-MM-ddTHH:mm:ss[.fff]Z).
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

    if (parsed >= 6) {
        tm.tm_year -= 1900;
        tm.tm_mon -= 1;
        time_t timestamp = timegm(&tm);
        return static_cast<int64_t>(timestamp) * 1000 + msec;
    }

    return 0;
}

std::string EasEventAdapter::FormatEasDate(int64_t timestamp)
{
    time_t secs = timestamp / 1000;
    int msec = timestamp % 1000;

    struct tm tm;
    gmtime_r(&secs, &tm);

    (void)msec;  // EAS DateTime is whole-second; millis are not transmitted.

    // Emit the compact/basic form Exchange expects, yyyyMMddTHHmmssZ.
    char buf[96];
    snprintf(buf, sizeof(buf), "%04d%02d%02dT%02d%02d%02dZ",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);

    return buf;
}

std::string EasEventAdapter::ConvertBusyStatus(int easStatus)
{
    switch (easStatus) {
        case 0: return "free";
        case 1: return "tentative";
        case 2: return "busy";
        case 3: return "outOfOffice";
        default: return "busy";
    }
}

std::string EasEventAdapter::ConvertSensitivity(int easSensitivity)
{
    switch (easSensitivity) {
        case 0: return "public";
        case 1: return "personal";
        case 2: return "private";
        case 3: return "confidential";
        default: return "public";
    }
}

namespace {

// [MS-ASCAL] TimeZone: a base64 TIME_ZONE_INFORMATION-style structure of 172
// bytes (Bias, StandardName, StandardDate, StandardBias, DaylightName,
// DaylightDate, DaylightBias). All zero is UTC with no daylight saving, which
// matches the UTC ("...Z") instants FormatEasDate() emits.
const char* const kUtcTimeZone =
    "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==";

// An all-day event has to start and end on a midnight of the TimeZone we send
// (UTC). webOS stores it as local midnight .. the end of the last local day, so
// carry the local calendar dates over to UTC midnights; the end is exclusive.
void AllDayBoundsUtc(MojInt64 dtstartMs, MojInt64 dtendMs, MojInt64& startOut, MojInt64& endOut)
{
    // A row stored by an earlier build of this service still has the server's
    // own form, which is what has to be sent.
    if (IsUtcMidnight(dtstartMs) && IsUtcMidnight(dtendMs) && dtendMs > dtstartMs) {
        startOut = dtstartMs;
        endOut = dtendMs;
        return;
    }

    time_t startSecs = static_cast<time_t>(dtstartMs / 1000);
    time_t endSecs = static_cast<time_t>(dtendMs / 1000);
    struct tm startTm;
    struct tm endTm;
    localtime_r(&startSecs, &startTm);
    localtime_r(&endSecs, &endTm);

    struct tm day = {};
    day.tm_year = startTm.tm_year;
    day.tm_mon = startTm.tm_mon;
    day.tm_mday = startTm.tm_mday;
    startOut = static_cast<MojInt64>(timegm(&day)) * 1000;

    const bool endsAtMidnight = (endTm.tm_hour == 0 && endTm.tm_min == 0 && endTm.tm_sec == 0);
    struct tm endDay = {};
    endDay.tm_year = endTm.tm_year;
    endDay.tm_mon = endTm.tm_mon;
    endDay.tm_mday = endTm.tm_mday + (endsAtMidnight ? 0 : 1);   // timegm normalises
    endOut = static_cast<MojInt64>(timegm(&endDay)) * 1000;
    if (endOut <= startOut) {
        endOut = startOut + static_cast<MojInt64>(24) * 60 * 60 * 1000;
    }
}

int BusyStatusToEas(const char* showTime)
{
    if (strcmp(showTime, "free") == 0)        return 0;
    if (strcmp(showTime, "tentative") == 0)   return 1;
    if (strcmp(showTime, "outOfOffice") == 0) return 3;
    return 2;   // busy
}

int SensitivityToEas(const char* privacy)
{
    if (strcmp(privacy, "personal") == 0)     return 1;
    if (strcmp(privacy, "private") == 0)      return 2;
    if (strcmp(privacy, "confidential") == 0) return 3;
    return 0;   // public / normal
}

// A note that came down as an HTML body may have been truncated on the way
// (BodyPreference TruncationSize). Sending it back would replace the full server
// body with our cut copy, so only plain text typed on the device goes up.
bool LooksLikeHtml(const MojString& text)
{
    const char* p = text.data();
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        ++p;
    }
    return *p == '<';
}

}  // namespace

void EasEventAdapter::EncodeToWbxml(const MojObject& dbObj, WbxmlEncoder& encoder,
                                    double protocolVersion, bool isAdd)
{
    bool found = false;
    const bool v16 = (protocolVersion >= 16.0);

    bool allDay = false;
    dbObj.get("allDay", allDay);

    // Times are sent in UTC. From 16.0 on an all-day item carries no TimeZone
    // and its StartTime/EndTime have no time component (MS-ASCAL AllDayEvent).
    if (!(v16 && allDay)) {
        encoder.Text(EasTagCode::Calendar_TimeZone, kUtcTimeZone);
    }
    encoder.TextInt(EasTagCode::Calendar_AllDayEvent, allDay ? 1 : 0);

    // A note goes up when it was written or edited here. One that is still what
    // the server sent stays out: the server keeps the body it has, which for a
    // meeting is the formatted invitation this plain text was made from.
    MojString note;
    bool unchanged = false;
    if (!isAdd && dbObj.get("note", note, found) == MojErrNone && found) {
        MojString sum;
        bool haveSum = false;
        unchanged = dbObj.get(NOTE_SUM, sum, haveSum) == MojErrNone && haveSum &&
                    NoteSum(std::string(note.data(), note.length())) == sum.data();
    }
    if (!unchanged && dbObj.get("note", note, found) == MojErrNone && found && !note.empty() &&
        !LooksLikeHtml(note)) {
        encoder.StartTag(EasTagCode::AirSyncBase_Body);
        encoder.TextInt(EasTagCode::AirSyncBase_Type, 1);
        encoder.Text(EasTagCode::AirSyncBase_Data, note.data());
        encoder.EndTag(EasTagCode::AirSyncBase_Body);
    }

    MojString showTime;
    if (dbObj.get("showTime", showTime, found) == MojErrNone && found) {
        encoder.TextInt(EasTagCode::Calendar_BusyStatus, BusyStatusToEas(showTime.data()));
    } else if (isAdd) {
        encoder.TextInt(EasTagCode::Calendar_BusyStatus, 2);
    }

    // The client must not send DtStamp from 16.0 on: the server answers such
    // an item with Status 6.
    if (!v16) {
        encoder.Text(EasTagCode::Calendar_DtStamp,
                     FormatEasDate(static_cast<int64_t>(time(NULL)) * 1000));
    }

    MojInt64 dtstart = 0;
    MojInt64 dtend = 0;
    const bool haveStart = dbObj.get("dtstart", dtstart);
    const bool haveEnd = dbObj.get("dtend", dtend);
    if (haveStart && !haveEnd) {
        dtend = dtstart;
    }
    if (haveStart && allDay) {
        MojInt64 startUtc = 0;
        MojInt64 endUtc = 0;
        AllDayBoundsUtc(dtstart, dtend, startUtc, endUtc);
        dtstart = startUtc;
        dtend = endUtc;
    }
    if (haveStart) {
        encoder.Text(EasTagCode::Calendar_EndTime, FormatEasDate(dtend));
    }

    // Location: a plain Calendar element up to 14.1, an AirSyncBase container
    // holding DisplayName from 16.0 on.
    MojString location;
    if (dbObj.get("location", location, found) == MojErrNone && found && !location.empty()) {
        if (protocolVersion >= 16.0) {
            encoder.StartTag(EasTagCode::AirSyncBase_Location);
            encoder.Text(EasTagCode::AirSyncBase_DisplayName, location.data());
            encoder.EndTag(EasTagCode::AirSyncBase_Location);
        } else {
            encoder.Text(EasTagCode::Calendar_Location, location.data());
        }
    } else if (!isAdd) {
        // Left out, the server keeps the location the item had: say it is gone.
        if (protocolVersion >= 16.0) {
            encoder.EmptyTag(EasTagCode::AirSyncBase_Location);
        } else {
            encoder.EmptyTag(EasTagCode::Calendar_Location);
        }
    }

    // A new item created here is a plain appointment, not a meeting.
    if (isAdd) {
        encoder.TextInt(EasTagCode::Calendar_MeetingStatus, 0);
    }

    // Reminder: minutes before start, from alarm[0]. An item without one gets
    // an empty element: left out, Exchange gives a new event its default
    // 15-minute reminder.
    int reminderMinutes = -1;
    MojObject alarms;
    if (dbObj.get("alarm", alarms) && alarms.type() == MojObject::TypeArray && alarms.size() > 0) {
        MojObject::ConstArrayIterator it = alarms.arrayBegin();
        if (it != alarms.arrayEnd()) {
            reminderMinutes = AlarmMinutesBefore(*it);
        }
    }
    if (reminderMinutes >= 0) {
        encoder.TextInt(EasTagCode::Calendar_Reminder, reminderMinutes);
    } else {
        encoder.EmptyTag(EasTagCode::Calendar_Reminder);
    }

    MojString privacy;
    if (dbObj.get("privacy", privacy, found) == MojErrNone && found) {
        encoder.TextInt(EasTagCode::Calendar_Sensitivity, SensitivityToEas(privacy.data()));
    } else if (isAdd) {
        encoder.TextInt(EasTagCode::Calendar_Sensitivity, 0);
    }

    MojString subject;
    if (dbObj.get("subject", subject, found) == MojErrNone && found) {
        encoder.Text(EasTagCode::Calendar_Subject, subject.data());
    }

    if (haveStart) {
        encoder.Text(EasTagCode::Calendar_StartTime, FormatEasDate(dtstart));
    }

    // UID is client-supplied only before 16.0 (from 16.0 the server owns it).
    if (!v16) {
        MojString uid;
        if (dbObj.get("icalUid", uid, found) == MojErrNone && found && !uid.empty()) {
            encoder.Text(EasTagCode::Calendar_UID, uid.data());
        }
    } else if (isAdd) {
        // UID is not allowed from 16.0 on. ClientUid takes the row's _id, which
        // stays the same when an Add is repeated, so the server can recognise an
        // item it already created.
        MojString id;
        if (dbObj.get("_id", id, found) == MojErrNone && found && !id.empty()) {
            encoder.Text(EasTagCode::Calendar_ClientUid, id.data());
        }
    }
}

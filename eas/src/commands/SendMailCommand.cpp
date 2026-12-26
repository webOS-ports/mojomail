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

#include "commands/SendMailCommand.h"
#include "EasClient.h"
#include "wbxml/WbxmlEncoder.h"
#include "wbxml/WbxmlParser.h"
#include "wbxml/EasTagCode.h"
#include "data/EasEmailAdapter.h"
#include "data/DatabaseInterface.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

MojLogger SendMailCommand::s_log("com.palm.eas.command.sendmail");

namespace {

const char* const kDays[]   = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
const char* const kMonths[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

// RFC 2822 date in the C locale (strftime's %a/%b are locale-dependent, so the
// day/month names are spelled out here to stay valid regardless of locale).
std::string Rfc2822Now()
{
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    char buf[64];
    snprintf(buf, sizeof(buf), "%s, %02d %s %04d %02d:%02d:%02d +0000",
             kDays[tm.tm_wday % 7], tm.tm_mday, kMonths[tm.tm_mon % 12],
             tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

bool ReadFileToString(const std::string& path, std::string& out)
{
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        return false;
    }
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        out.append(buf, n);
    }
    fclose(f);
    return true;
}

std::string GetStrField(const MojObject& obj, const MojChar* key)
{
    MojString s;
    bool found = false;
    if (obj.get(key, s, found) == MojErrNone && found) {
        return std::string(s.data(), s.length());
    }
    return std::string();
}

// Format one {addr,name} object as an RFC822 mailbox: `"name" <addr>` or `addr`.
std::string FormatAddress(const MojObject& addr)
{
    std::string email = GetStrField(addr, "addr");
    if (email.empty()) {
        return std::string();
    }
    std::string name = GetStrField(addr, "name");
    if (name.empty()) {
        return email;
    }
    return "\"" + name + "\" <" + email + ">";
}

} // namespace

SendMailCommand::SendMailCommand(EasClient& client, MojServiceMessage* msg,
                                 const MojObject& emailId)
    // HighPriority: sending is a user-initiated action, so it should not sit
    // behind a backlog of background Sync/Ping commands in the manager.
    : EasNetworkCommand(client, EasCommandType::SendMail, HighPriority)
    , m_emailId(emailId)
    , m_haveInline(false)
    , m_msg(msg)
    , m_replied(false)
    , m_httpStatus(0)
    , m_sendStatus(0)
    , m_getEmailSlot(this, &SendMailCommand::GetEmailResponse)
    , m_deleteEmailSlot(this, &SendMailCommand::DeleteEmailResponse)
{
}

SendMailCommand::SendMailCommand(EasClient& client, MojServiceMessage* msg,
                                 const MojObject& email, bool inlineEmail)
    // HighPriority: see the other SendMailCommand ctor.
    : EasNetworkCommand(client, EasCommandType::SendMail, HighPriority)
    , m_inlineEmail(email)
    , m_haveInline(inlineEmail)
    , m_msg(msg)
    , m_replied(false)
    , m_httpStatus(0)
    , m_sendStatus(0)
    , m_getEmailSlot(this, &SendMailCommand::GetEmailResponse)
    , m_deleteEmailSlot(this, &SendMailCommand::DeleteEmailResponse)
{
}

SendMailCommand::~SendMailCommand()
{
}

// Parses a ComposeMail:SendMail error response: <SendMail><Status>N</Status>...
class SendMailCommand::ResponseHandler : public WbxmlContentHandler
{
public:
    ResponseHandler(SendMailCommand& cmd) : m_cmd(cmd), m_currentTag(0) {}

    void StartElement(EasTagCode::EasTag tag) { m_currentTag = tag; }
    void EndElement(EasTagCode::EasTag tag) { (void)tag; m_currentTag = 0; }
    void Text(const std::string& text)
    {
        if (m_currentTag == EasTagCode::ComposeMail_Status) {
            m_cmd.m_sendStatus = atoi(text.c_str());
        }
    }
    void OpaqueData(const std::vector<unsigned char>& data) { (void)data; }

private:
    SendMailCommand&    m_cmd;
    EasTagCode::EasTag  m_currentTag;
};

void SendMailCommand::Run()
{
    MojLogInfo(s_log, "Running SendMail command");
    m_running = true;

    // Inline path: the email object was handed to us directly (compose), so
    // there is nothing to load from (or delete in) db8 -- build and send it.
    if (m_haveInline) {
        MojRefCountedPtr<EasCommand> selfRef(this);
        SendBuiltEmail(m_inlineEmail);
        return;
    }

    if (m_emailId.undefined()) {
        ReplyFail(MailError::INTERNAL_ERROR, "Missing emailId");
        Complete();
        return;
    }

    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    if (!db) {
        ReplyFail(MailError::INTERNAL_ERROR, "No database interface");
        Complete();
        return;
    }

    MojErr err = db->GetById(m_getEmailSlot, EasEmailAdapter::EAS_EMAIL_KIND, m_emailId);
    if (err != MojErrNone) {
        ReplyFail(MailError::INTERNAL_ERROR, "Failed to query email");
        Complete();
    }
}

MojErr SendMailCommand::GetEmailResponse(MojObject& response, MojErr errCode)
{
    // Pin ourselves for the duration: ReplyFail/Complete below can drop the last
    // reference held by the CommandManager, and we still touch members afterwards.
    MojRefCountedPtr<EasCommand> selfRef(this);

    if (errCode != MojErrNone) {
        ReplyFail(MailError::INTERNAL_ERROR, "Email lookup failed");
        Complete();
        return MojErrNone;
    }

    MojObject results, email;
    bool haveEmail = false;
    if (response.get("results", results)) {
        MojObject::ConstArrayIterator it = results.arrayBegin();
        if (it != results.arrayEnd()) {
            email = *it;
            haveEmail = true;
        }
    }
    if (!haveEmail) {
        ReplyFail(MailError::INTERNAL_ERROR, "Email not found");
        Complete();
        return MojErrNone;
    }

    SendBuiltEmail(email);
    return MojErrNone;
}

void SendMailCommand::SendBuiltEmail(const MojObject& email)
{
    std::string mime;
    if (!BuildMime(email, mime)) {
        ReplyFail(MailError::INTERNAL_ERROR, "Failed to build message");
        Complete();
        return;
    }

    // Choose the wire format by negotiated protocol version.
    double version = atof(GetClient().GetProtocolVersion().c_str());
    if (version >= 14.0) {
        char clientId[64];
        snprintf(clientId, sizeof(clientId), "LUNEOS%ld", (long)time(NULL));
        std::vector<unsigned char> wbxml = BuildComposeMailWbxml(mime, clientId);
        SendRequest(wbxml);  // application/vnd.ms-sync.wbxml
    } else {
        std::vector<unsigned char> body(mime.begin(), mime.end());
        SendRequest(body, "message/rfc822");
    }

    bool ok = (m_httpStatus == 200 && (m_sendStatus == 0 || m_sendStatus == 1));
    if (!ok) {
        char buf[96];
        snprintf(buf, sizeof(buf), "SendMail failed (HTTP %d, status %d)",
                 m_httpStatus, m_sendStatus);
        ReplyFail(MailError::INTERNAL_ERROR, buf);
        Complete();
        return;
    }

    MojLogInfo(s_log, "SendMail succeeded");
    ReplyOk();

    // Best-effort delete of the outbox/draft copy now the server has the message
    // -- only for the db path (the inline/compose path has no stored copy). The
    // delete slot keeps this command alive for its response (same pattern as
    // SyncCommand's fire-and-forget db writes), so Complete() here is safe.
    if (!m_haveInline && !m_emailId.undefined()) {
        MojLogInfo(s_log, "Removing local outbox copy");
        DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
        if (db) {
            std::vector<MojObject> ids;
            ids.push_back(m_emailId);
            (void)db->DeleteByIds(m_deleteEmailSlot, EasEmailAdapter::EAS_EMAIL_KIND, ids);
        }
    }
    Complete();
}

MojErr SendMailCommand::DeleteEmailResponse(MojObject& response, MojErr errCode)
{
    (void)response;
    if (errCode != MojErrNone) {
        MojLogWarning(s_log, "Deleting sent outbox copy failed: %d", (int)errCode);
    }
    return MojErrNone;
}

void SendMailCommand::HandleHttpResponse(int statusCode,
                                         const std::vector<unsigned char>& body)
{
    m_httpStatus = statusCode;
    MojLogInfo(s_log, "SendMail HTTP response: %d, body size: %zu",
               statusCode, body.size());

    // Success for ComposeMail:SendMail is an empty 200 body. A non-empty body
    // carries <SendMail><Status>...</Status> describing an error.
    if (statusCode == 200 && !body.empty()) {
        ResponseHandler handler(*this);
        WbxmlParser parser(handler);
        if (!parser.HandleInput(reinterpret_cast<const char*>(body.data()),
                                static_cast<unsigned int>(body.size()))) {
            MojLogWarning(s_log, "Could not parse SendMail response");
        }
    }
}

bool SendMailCommand::BuildMime(const MojObject& email, std::string& mimeOut)
{
    std::string subject = GetStrField(email, "subject");

    // From
    std::string fromLine;
    MojObject from;
    if (email.get("from", from)) {
        fromLine = FormatAddress(from);
    }

    // Recipients live in a single "to" array with a per-entry "type"
    // (to/cc/bcc). Group them for the To:/Cc: headers (Bcc is not emitted).
    std::string toLine, ccLine;
    MojObject recipients;
    if (email.get("to", recipients)) {
        for (MojObject::ConstArrayIterator it = recipients.arrayBegin();
             it != recipients.arrayEnd(); ++it) {
            std::string type = GetStrField(*it, "type");
            std::string addr = FormatAddress(*it);
            if (addr.empty()) {
                continue;
            }
            if (type == "cc") {
                if (!ccLine.empty()) ccLine += ", ";
                ccLine += addr;
            } else if (type == "bcc") {
                // Not emitted in headers.
            } else {
                if (!toLine.empty()) toLine += ", ";
                toLine += addr;
            }
        }
    }

    // Body part: the EAS transport stores the body as an on-disk part
    // (parts[].path, type "body").
    std::string body;
    std::string bodyMime = "text/plain";
    MojObject parts;
    if (email.get("parts", parts)) {
        for (MojObject::ConstArrayIterator it = parts.arrayBegin();
             it != parts.arrayEnd(); ++it) {
            std::string type = GetStrField(*it, "type");
            if (type == "body") {
                std::string mt = GetStrField(*it, "mimeType");
                if (!mt.empty()) bodyMime = mt;
                // Compose hands the body inline as parts[].content; the
                // outbox/db path stores it on disk as parts[].path. Prefer
                // inline content, fall back to the file.
                std::string content = GetStrField(*it, "content");
                if (!content.empty()) {
                    body = content;
                } else {
                    std::string path = GetStrField(*it, "path");
                    if (!path.empty()) {
                        (void)ReadFileToString(path, body);
                    }
                }
                break;
            }
        }
    }

    std::string& out = mimeOut;
    out.clear();
    out.reserve(body.size() + 512);
    if (!fromLine.empty()) out += "From: " + fromLine + "\r\n";
    if (!toLine.empty())   out += "To: " + toLine + "\r\n";
    if (!ccLine.empty())   out += "Cc: " + ccLine + "\r\n";
    out += "Subject: " + subject + "\r\n";
    out += "Date: " + Rfc2822Now() + "\r\n";
    out += "MIME-Version: 1.0\r\n";
    out += "Content-Type: " + bodyMime + "; charset=utf-8\r\n";
    out += "Content-Transfer-Encoding: 8bit\r\n";
    out += "\r\n";
    out += body;
    // NOTE: attachments are not yet serialised into the outgoing MIME (body only);
    // see the module notes. Exchange accepts a single-part message fine.
    return true;
}

std::vector<unsigned char> SendMailCommand::BuildComposeMailWbxml(const std::string& mime,
                                                                  const std::string& clientId)
{
    WbxmlEncoder encoder;
    encoder.StartTag(EasTagCode::ComposeMail_SendMail);
    encoder.Text(EasTagCode::ComposeMail_ClientId, clientId);
    encoder.EmptyTag(EasTagCode::ComposeMail_SaveInSentItems);
    encoder.StartTag(EasTagCode::ComposeMail_Mime);
    encoder.WriteOpaqueData(reinterpret_cast<const unsigned char*>(mime.data()), mime.size());
    encoder.EndTag(EasTagCode::ComposeMail_Mime);
    encoder.EndTag(EasTagCode::ComposeMail_SendMail);
    return encoder.GetWbxml();
}

void SendMailCommand::ReplyOk()
{
    if (m_replied || !m_msg.get()) {
        return;
    }
    m_replied = true;
    MojObject reply;
    reply.putBool("returnValue", true);
    m_msg->reply(reply);
}

void SendMailCommand::ReplyFail(MailError::ErrorCode code, const std::string& text)
{
    MojLogError(s_log, "SendMail failed: %s", text.c_str());
    if (m_replied || !m_msg.get()) {
        return;
    }
    m_replied = true;
    MojObject reply;
    reply.putBool("returnValue", false);
    reply.putInt("errorCode", code);
    reply.putString("errorText", text.c_str());
    m_msg->reply(reply);
}

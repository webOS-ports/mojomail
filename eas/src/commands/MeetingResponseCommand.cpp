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

#include "commands/MeetingResponseCommand.h"
#include "EasClient.h"
#include "wbxml/WbxmlEncoder.h"
#include "wbxml/WbxmlParser.h"
#include "wbxml/EasTagCode.h"
#include "data/EasEmailAdapter.h"
#include "data/DatabaseInterface.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

MojLogger MeetingResponseCommand::s_log("com.palm.eas.command.meetingresponse");

MeetingResponseCommand::MeetingResponseCommand(EasClient& client, MojServiceMessage* msg,
                                               const MojObject& emailId, int userResponse)
    : EasNetworkCommand(client, EasCommandType::MeetingResponse)
    , m_emailId(emailId)
    , m_userResponse(userResponse)
    , m_msg(msg)
    , m_replied(false)
    , m_httpStatus(0)
    , m_status(0)
    , m_getEmailSlot(this, &MeetingResponseCommand::GetEmailResponse)
{
}

MeetingResponseCommand::~MeetingResponseCommand()
{
}

// Parses <MeetingResponse><Result><RequestId/><Status/><CalendarId/></Result>.
class MeetingResponseCommand::ResponseHandler : public WbxmlContentHandler
{
public:
    ResponseHandler(MeetingResponseCommand& cmd) : m_cmd(cmd), m_currentTag(0) {}

    void StartElement(EasTagCode::EasTag tag) { m_currentTag = tag; }
    void EndElement(EasTagCode::EasTag tag) { (void)tag; m_currentTag = 0; }
    void Text(const std::string& text)
    {
        if (m_currentTag == EasTagCode::MeetingResponse_Status) {
            m_cmd.m_status = atoi(text.c_str());
        }
    }
    void OpaqueData(const std::vector<unsigned char>& data) { (void)data; }

private:
    MeetingResponseCommand& m_cmd;
    EasTagCode::EasTag      m_currentTag;
};

void MeetingResponseCommand::Run()
{
    MojLogInfo(s_log, "Running MeetingResponse command (response=%d)", m_userResponse);
    m_running = true;

    if (m_userResponse < 1 || m_userResponse > 3) {
        ReplyFail(MailError::INTERNAL_ERROR, "response must be 1 (accept), 2 (tentative) or 3 (decline)");
        Complete();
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

MojErr MeetingResponseCommand::GetEmailResponse(MojObject& response, MojErr errCode)
{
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
        ReplyFail(MailError::INTERNAL_ERROR, "Meeting request not found");
        Complete();
        return MojErrNone;
    }

    MojString serverId;
    bool found = false;
    if (email.get(EasEmailAdapter::SERVER_ID, serverId, found) == MojErrNone && found) {
        m_requestId.assign(serverId.data(), serverId.length());
    }
    MojObject folderId;
    if (m_requestId.empty() || !email.get("folderId", folderId) ||
        !GetClient().GetFolderServerId(folderId, m_collectionId)) {
        ReplyFail(MailError::INTERNAL_ERROR, "Could not resolve meeting request collection");
        Complete();
        return MojErrNone;
    }

    WbxmlEncoder encoder;
    encoder.StartTag(EasTagCode::MeetingResponse_MeetingResponse);
    encoder.StartTag(EasTagCode::MeetingResponse_Request);
    encoder.TextInt(EasTagCode::MeetingResponse_UserResponse, m_userResponse);
    encoder.Text(EasTagCode::MeetingResponse_CollectionId, m_collectionId);
    encoder.Text(EasTagCode::MeetingResponse_RequestId, m_requestId);
    encoder.EndTag(EasTagCode::MeetingResponse_Request);
    encoder.EndTag(EasTagCode::MeetingResponse_MeetingResponse);

    SendRequest(encoder.GetWbxml());

    bool ok = (m_httpStatus == 200 && m_status == 1);
    if (!ok) {
        char buf[96];
        snprintf(buf, sizeof(buf), "MeetingResponse failed (HTTP %d, status %d)",
                 m_httpStatus, m_status);
        ReplyFail(MailError::INTERNAL_ERROR, buf);
        Complete();
        return MojErrNone;
    }

    MojLogInfo(s_log, "MeetingResponse succeeded");
    ReplyOk();
    Complete();
    return MojErrNone;
}

void MeetingResponseCommand::HandleHttpResponse(int statusCode,
                                                const std::vector<unsigned char>& body)
{
    m_httpStatus = statusCode;
    MojLogInfo(s_log, "MeetingResponse HTTP response: %d, body size: %zu",
               statusCode, body.size());

    if (statusCode == 200 && !body.empty()) {
        ResponseHandler handler(*this);
        WbxmlParser parser(handler);
        if (!parser.HandleInput(reinterpret_cast<const char*>(body.data()),
                                static_cast<unsigned int>(body.size()))) {
            MojLogWarning(s_log, "Could not parse MeetingResponse response");
        }
    }
}

void MeetingResponseCommand::ReplyOk()
{
    if (m_replied || !m_msg.get()) {
        return;
    }
    m_replied = true;
    MojObject reply;
    reply.putBool("returnValue", true);
    m_msg->reply(reply);
}

void MeetingResponseCommand::ReplyFail(MailError::ErrorCode code, const std::string& text)
{
    MojLogError(s_log, "MeetingResponse failed: %s", text.c_str());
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

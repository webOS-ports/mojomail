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

#include "commands/MoveEmailCommand.h"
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

MojLogger MoveEmailCommand::s_log("com.palm.eas.command.move");

MoveEmailCommand::MoveEmailCommand(EasClient& client, MojServiceMessage* msg,
                                   const std::vector<MojObject>& emailIds,
                                   const MojObject& destFolderId)
    : EasNetworkCommand(client, EasCommandType::MoveItems)
    , m_emailIds(emailIds)
    , m_destFolderId(destFolderId)
    , m_msg(msg)
    , m_replied(false)
    , m_httpStatus(0)
    , m_moveCount(0)
    , m_moveFailures(0)
    , m_getEmailsSlot(this, &MoveEmailCommand::GetEmailsResponse)
{
}

MoveEmailCommand::~MoveEmailCommand()
{
}

// Parses MoveItems responses: <Response><SrcMsgId/><Status/><DstMsgId/></Response>.
// Move Status 3 = success ([MS-ASCMD] 2.2.3.166.4).
class MoveEmailCommand::ResponseHandler : public WbxmlContentHandler
{
public:
    ResponseHandler(MoveEmailCommand& cmd) : m_cmd(cmd), m_currentTag(0) {}

    void StartElement(EasTagCode::EasTag tag) { m_currentTag = tag; }
    void EndElement(EasTagCode::EasTag tag) { (void)tag; m_currentTag = 0; }
    void Text(const std::string& text)
    {
        if (m_currentTag == EasTagCode::Move_Status) {
            m_cmd.m_moveCount++;
            if (atoi(text.c_str()) != 3) {
                m_cmd.m_moveFailures++;
            }
        }
    }
    void OpaqueData(const std::vector<unsigned char>& data) { (void)data; }

private:
    MoveEmailCommand&   m_cmd;
    EasTagCode::EasTag  m_currentTag;
};

void MoveEmailCommand::Run()
{
    MojLogInfo(s_log, "Running MoveEmail command (%zu items)", m_emailIds.size());
    m_running = true;

    if (m_emailIds.empty()) {
        ReplyFail(MailError::INTERNAL_ERROR, "No emailIds to move");
        Complete();
        return;
    }

    if (!GetClient().GetFolderServerId(m_destFolderId, m_dstServerId)) {
        ReplyFail(MailError::INTERNAL_ERROR, "Unknown destination folder");
        Complete();
        return;
    }

    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    if (!db) {
        ReplyFail(MailError::INTERNAL_ERROR, "No database interface");
        Complete();
        return;
    }

    MojErr err = db->GetItemsByIds(m_getEmailsSlot, EasEmailAdapter::EAS_EMAIL_KIND, m_emailIds);
    if (err != MojErrNone) {
        ReplyFail(MailError::INTERNAL_ERROR, "Failed to query emails");
        Complete();
    }
}

MojErr MoveEmailCommand::GetEmailsResponse(MojObject& response, MojErr errCode)
{
    MojRefCountedPtr<EasCommand> selfRef(this);

    if (errCode != MojErrNone) {
        ReplyFail(MailError::INTERNAL_ERROR, "Email lookup failed");
        Complete();
        return MojErrNone;
    }

    // Build one <Move> per resolvable message (serverId + source collection id).
    WbxmlEncoder encoder;
    encoder.StartTag(EasTagCode::Move_MoveItems);

    int built = 0;
    MojObject results;
    if (response.get("results", results)) {
        for (MojObject::ConstArrayIterator it = results.arrayBegin();
             it != results.arrayEnd(); ++it) {
            MojString serverId;
            bool found = false;
            if (it->get(EasEmailAdapter::SERVER_ID, serverId, found) != MojErrNone || !found) {
                continue;
            }
            MojObject srcFolderId;
            if (!it->get("folderId", srcFolderId)) {
                continue;
            }
            std::string srcServerId;
            if (!GetClient().GetFolderServerId(srcFolderId, srcServerId)) {
                MojLogWarning(s_log, "Move: unknown source folder for a message, skipping");
                continue;
            }

            encoder.StartTag(EasTagCode::Move_Move);
            encoder.Text(EasTagCode::Move_SrcMsgId, std::string(serverId.data(), serverId.length()));
            encoder.Text(EasTagCode::Move_SrcFldId, srcServerId);
            encoder.Text(EasTagCode::Move_DstFldId, m_dstServerId);
            encoder.EndTag(EasTagCode::Move_Move);
            built++;
        }
    }

    encoder.EndTag(EasTagCode::Move_MoveItems);

    if (built == 0) {
        ReplyFail(MailError::INTERNAL_ERROR, "No movable messages resolved");
        Complete();
        return MojErrNone;
    }

    SendRequest(encoder.GetWbxml());

    bool ok = (m_httpStatus == 200 && m_moveFailures == 0 && m_moveCount > 0);
    if (!ok) {
        char buf[112];
        snprintf(buf, sizeof(buf), "Move failed (HTTP %d, %d/%d items failed)",
                 m_httpStatus, m_moveFailures, m_moveCount);
        ReplyFail(MailError::INTERNAL_ERROR, buf);
        Complete();
        return MojErrNone;
    }

    // Local db8 reconciliation (folderId update / removal from the source folder)
    // is handled by the next Sync of the affected folders.
    MojLogInfo(s_log, "Move succeeded for %d item(s)", m_moveCount);
    ReplyOk();
    Complete();
    return MojErrNone;
}

void MoveEmailCommand::HandleHttpResponse(int statusCode,
                                          const std::vector<unsigned char>& body)
{
    m_httpStatus = statusCode;
    MojLogInfo(s_log, "MoveItems HTTP response: %d, body size: %zu",
               statusCode, body.size());

    if (statusCode == 200 && !body.empty()) {
        ResponseHandler handler(*this);
        WbxmlParser parser(handler);
        if (!parser.HandleInput(reinterpret_cast<const char*>(body.data()),
                                static_cast<unsigned int>(body.size()))) {
            MojLogWarning(s_log, "Could not parse MoveItems response");
        }
    }
}

void MoveEmailCommand::ReplyOk()
{
    if (m_replied || !m_msg.get()) {
        return;
    }
    m_replied = true;
    MojObject reply;
    reply.putBool("returnValue", true);
    m_msg->reply(reply);
}

void MoveEmailCommand::ReplyFail(MailError::ErrorCode code, const std::string& text)
{
    MojLogError(s_log, "MoveEmail failed: %s", text.c_str());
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

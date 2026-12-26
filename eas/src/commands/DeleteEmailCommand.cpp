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

#include "commands/DeleteEmailCommand.h"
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

MojLogger DeleteEmailCommand::s_log("com.palm.eas.command.delete");

DeleteEmailCommand::DeleteEmailCommand(EasClient& client, MojServiceMessage* msg,
                                       const MojObject& folderId,
                                       const std::vector<MojObject>& emailIds,
                                       bool deletesAsMoves)
    : EasNetworkCommand(client, EasCommandType::Sync)
    , m_folderId(folderId)
    , m_emailIds(emailIds)
    , m_deletesAsMoves(deletesAsMoves)
    , m_msg(msg)
    , m_replied(false)
    , m_httpStatus(0)
    , m_status(0)
    , m_getEmailsSlot(this, &DeleteEmailCommand::GetEmailsResponse)
    , m_deleteLocalSlot(this, &DeleteEmailCommand::DeleteLocalResponse)
{
}

DeleteEmailCommand::~DeleteEmailCommand()
{
}

// Parses the Sync response for the collection Status and new SyncKey.
class DeleteEmailCommand::ResponseHandler : public WbxmlContentHandler
{
public:
    ResponseHandler(DeleteEmailCommand& cmd) : m_cmd(cmd), m_currentTag(0) {}

    void StartElement(EasTagCode::EasTag tag) { m_currentTag = tag; }
    void EndElement(EasTagCode::EasTag tag) { (void)tag; m_currentTag = 0; }
    void Text(const std::string& text)
    {
        switch (m_currentTag) {
            case EasTagCode::AirSync_Status:
                m_cmd.m_status = atoi(text.c_str());
                break;
            case EasTagCode::AirSync_SyncKey:
                m_cmd.m_newSyncKey = text;
                break;
            default:
                break;
        }
    }
    void OpaqueData(const std::vector<unsigned char>& data) { (void)data; }

private:
    DeleteEmailCommand& m_cmd;
    EasTagCode::EasTag  m_currentTag;
};

void DeleteEmailCommand::Run()
{
    MojLogInfo(s_log, "Running DeleteEmail command (%zu items)", m_emailIds.size());
    m_running = true;

    if (m_emailIds.empty()) {
        ReplyFail(MailError::INTERNAL_ERROR, "No emailIds to delete");
        Complete();
        return;
    }

    if (!GetClient().GetFolderServerId(m_folderId, m_folderServerId)) {
        ReplyFail(MailError::INTERNAL_ERROR, "Unknown folder");
        Complete();
        return;
    }

    m_syncKey = GetClient().GetFolderSyncKeyByServerId(m_folderServerId);
    if (m_syncKey.empty() || m_syncKey == "0") {
        ReplyFail(MailError::INTERNAL_ERROR, "Folder not yet synced (no sync key)");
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

MojErr DeleteEmailCommand::GetEmailsResponse(MojObject& response, MojErr errCode)
{
    MojRefCountedPtr<EasCommand> selfRef(this);

    if (errCode != MojErrNone) {
        ReplyFail(MailError::INTERNAL_ERROR, "Email lookup failed");
        Complete();
        return MojErrNone;
    }

    MojObject results;
    if (response.get("results", results)) {
        for (MojObject::ConstArrayIterator it = results.arrayBegin();
             it != results.arrayEnd(); ++it) {
            MojString serverId;
            bool found = false;
            if (it->get(EasEmailAdapter::SERVER_ID, serverId, found) == MojErrNone && found) {
                m_serverIds.push_back(std::string(serverId.data(), serverId.length()));
            }
        }
    }

    if (m_serverIds.empty()) {
        ReplyFail(MailError::INTERNAL_ERROR, "No server ids resolved for delete");
        Complete();
        return MojErrNone;
    }

    // Build the delete-via-Sync request.
    WbxmlEncoder encoder;
    encoder.StartTag(EasTagCode::AirSync_Sync);
    encoder.StartTag(EasTagCode::AirSync_Collections);
    encoder.StartTag(EasTagCode::AirSync_Collection);
    // airsync:Class is intentionally omitted (14.0+ derives it from CollectionId;
    // see SyncCommand).
    encoder.Text(EasTagCode::AirSync_SyncKey, m_syncKey);
    encoder.Text(EasTagCode::AirSync_CollectionId, m_folderServerId);
    encoder.TextInt(EasTagCode::AirSync_DeletesAsMoves, m_deletesAsMoves ? 1 : 0);
    encoder.TextInt(EasTagCode::AirSync_GetChanges, 0);
    encoder.StartTag(EasTagCode::AirSync_Commands);
    for (size_t i = 0; i < m_serverIds.size(); ++i) {
        encoder.StartTag(EasTagCode::AirSync_Delete);
        encoder.Text(EasTagCode::AirSync_ServerId, m_serverIds[i]);
        encoder.EndTag(EasTagCode::AirSync_Delete);
    }
    encoder.EndTag(EasTagCode::AirSync_Commands);
    encoder.EndTag(EasTagCode::AirSync_Collection);
    encoder.EndTag(EasTagCode::AirSync_Collections);
    encoder.EndTag(EasTagCode::AirSync_Sync);

    SendRequest(encoder.GetWbxml());

    if (m_httpStatus != 200 || (m_status != 0 && m_status != 1)) {
        char buf[96];
        snprintf(buf, sizeof(buf), "Delete failed (HTTP %d, status %d)", m_httpStatus, m_status);
        ReplyFail(MailError::INTERNAL_ERROR, buf);
        Complete();
        return MojErrNone;
    }

    // Keep this process's folder working set current so the next Sync uses the
    // post-delete key (see EasClient::UpdateFolderSyncKey).
    if (!m_newSyncKey.empty()) {
        GetClient().UpdateFolderSyncKey(m_folderServerId, m_newSyncKey);
    }

    MojLogInfo(s_log, "Delete succeeded; removing %zu local copies", m_emailIds.size());
    ReplyOk();

    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    if (db) {
        (void)db->DeleteByIds(m_deleteLocalSlot, EasEmailAdapter::EAS_EMAIL_KIND, m_emailIds);
    }
    Complete();
    return MojErrNone;
}

MojErr DeleteEmailCommand::DeleteLocalResponse(MojObject& response, MojErr errCode)
{
    (void)response;
    if (errCode != MojErrNone) {
        MojLogWarning(s_log, "Deleting local copies failed: %d", (int)errCode);
    }
    return MojErrNone;
}

void DeleteEmailCommand::HandleHttpResponse(int statusCode,
                                            const std::vector<unsigned char>& body)
{
    m_httpStatus = statusCode;
    MojLogInfo(s_log, "Delete(Sync) HTTP response: %d, body size: %zu",
               statusCode, body.size());

    if (statusCode == 200 && !body.empty()) {
        ResponseHandler handler(*this);
        WbxmlParser parser(handler);
        if (!parser.HandleInput(reinterpret_cast<const char*>(body.data()),
                                static_cast<unsigned int>(body.size()))) {
            MojLogWarning(s_log, "Could not parse delete(Sync) response");
        }
    }
}

void DeleteEmailCommand::ReplyOk()
{
    if (m_replied || !m_msg.get()) {
        return;
    }
    m_replied = true;
    MojObject reply;
    reply.putBool("returnValue", true);
    m_msg->reply(reply);
}

void DeleteEmailCommand::ReplyFail(MailError::ErrorCode code, const std::string& text)
{
    MojLogError(s_log, "DeleteEmail failed: %s", text.c_str());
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

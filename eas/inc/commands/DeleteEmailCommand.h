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

#ifndef DELETEEMAILCOMMAND_H_
#define DELETEEMAILCOMMAND_H_

#include "commands/EasCommand.h"
#include "core/MojObject.h"
#include "core/MojServiceMessage.h"
#include "db/MojDbClient.h"
#include <string>
#include <vector>

/**
 * DeleteEmailCommand - delete messages via a Sync command.
 *
 * EAS has no standalone "delete" command; deletions are uploaded inside a Sync:
 *   <Sync><Collections><Collection>
 *     <SyncKey>..</SyncKey><CollectionId>..</CollectionId>
 *     <DeletesAsMoves>1</DeletesAsMoves>
 *     <Commands><Delete><ServerId>..</ServerId></Delete>...</Commands>
 *   </Collection></Collections></Sync>
 * With <DeletesAsMoves>1</DeletesAsMoves> the server moves the items to Deleted
 * Items; with 0 they are permanently removed. ([MS-ASCMD] 2.2.3.42 / Sync)
 *
 * Resolves the handed emailIds to EAS serverIds via db8, takes the collection id
 * and current Sync key from the folder working set, deletes the local copies on
 * success, and replies to the bus caller directly.
 */
class DeleteEmailCommand : public EasNetworkCommand
{
public:
    DeleteEmailCommand(EasClient& client, MojServiceMessage* msg,
                       const MojObject& folderId,
                       const std::vector<MojObject>& emailIds,
                       bool deletesAsMoves);
    virtual ~DeleteEmailCommand();

    virtual void Run();

protected:
    virtual void HandleHttpResponse(int statusCode,
                                    const std::vector<unsigned char>& body);

    static MojLogger s_log;

private:
    class ResponseHandler;

    MojErr GetEmailsResponse(MojObject& response, MojErr errCode);
    MojErr DeleteLocalResponse(MojObject& response, MojErr errCode);

    void ReplyOk();
    void ReplyFail(MailError::ErrorCode code, const std::string& text);

    MojObject                               m_folderId;
    std::vector<MojObject>                  m_emailIds;
    bool                                    m_deletesAsMoves;

    MojRefCountedPtr<MojServiceMessage>     m_msg;
    bool                                    m_replied;

    std::string                             m_folderServerId;
    std::string                             m_syncKey;
    std::string                             m_newSyncKey;
    std::vector<std::string>                m_serverIds;

    int                                     m_httpStatus;
    int                                     m_status;  // AirSync Status

    MojDbClient::Signal::Slot<DeleteEmailCommand>  m_getEmailsSlot;
    MojDbClient::Signal::Slot<DeleteEmailCommand>  m_deleteLocalSlot;
};

#endif /* DELETEEMAILCOMMAND_H_ */

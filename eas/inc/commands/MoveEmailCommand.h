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

#ifndef MOVEEMAILCOMMAND_H_
#define MOVEEMAILCOMMAND_H_

#include "commands/EasCommand.h"
#include "core/MojObject.h"
#include "core/MojServiceMessage.h"
#include "db/MojDbClient.h"
#include <string>
#include <vector>

/**
 * MoveEmailCommand - EAS MoveItems ([MS-ASCMD] 2.2.2.10)
 *
 *   <MoveItems>
 *     <Move><SrcMsgId>..</SrcMsgId><SrcFldId>..</SrcFldId><DstFldId>..</DstFldId></Move>
 *     ...
 *   </MoveItems>
 *
 * Resolves the handed emailIds to EAS serverIds (and their source collection ids)
 * via db8, maps the destination folder db8 _id to its EAS collection id from the
 * folder working set, and replies to the bus caller. Per-item server Status 3
 * means the move succeeded. Local db8 reconciliation is left to the next Sync.
 */
class MoveEmailCommand : public EasNetworkCommand
{
public:
    MoveEmailCommand(EasClient& client, MojServiceMessage* msg,
                     const std::vector<MojObject>& emailIds,
                     const MojObject& destFolderId);
    virtual ~MoveEmailCommand();

    virtual void Run();

protected:
    virtual void HandleHttpResponse(int statusCode,
                                    const std::vector<unsigned char>& body);

    static MojLogger s_log;

private:
    class ResponseHandler;

    MojErr GetEmailsResponse(MojObject& response, MojErr errCode);

    void ReplyOk();
    void ReplyFail(MailError::ErrorCode code, const std::string& text);

    std::vector<MojObject>                  m_emailIds;
    MojObject                               m_destFolderId;
    std::string                             m_dstServerId;

    MojRefCountedPtr<MojServiceMessage>     m_msg;
    bool                                    m_replied;

    int                                     m_httpStatus;
    int                                     m_moveCount;     // responses parsed
    int                                     m_moveFailures;  // Status != 3

    MojDbClient::Signal::Slot<MoveEmailCommand>  m_getEmailsSlot;
};

#endif /* MOVEEMAILCOMMAND_H_ */

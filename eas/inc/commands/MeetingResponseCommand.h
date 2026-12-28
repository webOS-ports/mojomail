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

#ifndef MEETINGRESPONSECOMMAND_H_
#define MEETINGRESPONSECOMMAND_H_

#include "commands/EasCommand.h"
#include "core/MojObject.h"
#include "core/MojServiceMessage.h"
#include "db/MojDbClient.h"
#include <string>
#include <vector>

/**
 * MeetingResponseCommand - EAS MeetingResponse ([MS-ASCMD] 2.2.2.9)
 *
 *   <MeetingResponse>
 *     <Request>
 *       <UserResponse>1|2|3</UserResponse>   (1=accept, 2=tentative, 3=decline)
 *       <CollectionId>..</CollectionId>      (collection of the meeting request)
 *       <RequestId>..</RequestId>            (serverId of the request item)
 *     </Request>
 *   </MeetingResponse>
 *
 * Resolves the handed emailId (a meeting-request message) to its serverId and
 * collection id via db8, then replies to the bus caller. Result Status 1 =
 * success.
 */
class MeetingResponseCommand : public EasNetworkCommand
{
public:
    MeetingResponseCommand(EasClient& client, MojServiceMessage* msg,
                           const MojObject& emailId, int userResponse);
    virtual ~MeetingResponseCommand();

    virtual void Run();

protected:
    virtual void HandleHttpResponse(int statusCode,
                                    const std::vector<unsigned char>& body);

    static MojLogger s_log;

private:
    class ResponseHandler;

    MojErr GetEmailResponse(MojObject& response, MojErr errCode);

    void ReplyOk();
    void ReplyFail(MailError::ErrorCode code, const std::string& text);

    MojObject                               m_emailId;
    int                                     m_userResponse;

    std::string                             m_collectionId;
    std::string                             m_requestId;

    MojRefCountedPtr<MojServiceMessage>     m_msg;
    bool                                    m_replied;

    int                                     m_httpStatus;
    int                                     m_status;  // MeetingResponse Result Status

    MojDbClient::Signal::Slot<MeetingResponseCommand>  m_getEmailSlot;
};

#endif /* MEETINGRESPONSECOMMAND_H_ */

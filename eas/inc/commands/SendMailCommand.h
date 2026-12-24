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

#ifndef SENDMAILCOMMAND_H_
#define SENDMAILCOMMAND_H_

#include "commands/EasCommand.h"
#include "core/MojObject.h"
#include "core/MojServiceMessage.h"
#include "db/MojDbClient.h"
#include <string>
#include <vector>

/**
 * SendMailCommand - EAS SendMail
 *
 * Reads the composed/outbox email (com.palm.email) by its db8 _id, serialises it
 * to an RFC822 MIME message, and sends it to the Exchange server.
 *
 * Two wire formats, chosen by the negotiated protocol version (see
 * [MS-ASCMD] 2.2.2.16 / [MS-ASHTTP]):
 *   - protocol 14.0+  : WBXML ComposeMail:SendMail with <ClientId>,
 *                       <SaveInSentItems/> and the MIME as an opaque <Mime>.
 *   - protocol <14.0  : the raw MIME message as the POST body (Cmd=SendMail).
 * Exchange Online negotiates 14.1/16.x, so the WBXML path is the one that runs
 * in practice; the raw-MIME path matches the original webOS EasSendMail and is
 * kept for older servers.
 *
 * On success the local (outbox) copy is deleted. The bus caller is replied to
 * directly from this command.
 */
class SendMailCommand : public EasNetworkCommand
{
public:
    // Send an email already persisted in db8 (outbox/draft): looked up by _id,
    // and the local copy is deleted on success.
    SendMailCommand(EasClient& client, MojServiceMessage* msg, const MojObject& emailId);
    // Send an inline email object supplied directly on the bus (the Email app's
    // compose path hands the whole com.palm.email object, body as parts[].content).
    // Nothing is read from or deleted in db8. The trailing bool disambiguates
    // this from the emailId constructor.
    SendMailCommand(EasClient& client, MojServiceMessage* msg, const MojObject& email,
                    bool inlineEmail);
    virtual ~SendMailCommand();

    virtual void Run();

protected:
    virtual void HandleHttpResponse(int statusCode,
                                    const std::vector<unsigned char>& body);

    static MojLogger s_log;

private:
    class ResponseHandler;

    MojErr GetEmailResponse(MojObject& response, MojErr errCode);
    MojErr DeleteEmailResponse(MojObject& response, MojErr errCode);

    // Build the MIME, pick the wire format, send, reply, and (for the db path)
    // delete the local copy. Shared by the emailId and inline-email paths.
    void SendBuiltEmail(const MojObject& email);

    // Build the RFC822 MIME message from a com.palm.email db object.
    bool BuildMime(const MojObject& email, std::string& mimeOut);
    std::vector<unsigned char> BuildComposeMailWbxml(const std::string& mime,
                                                     const std::string& clientId);

    void ReplyOk();
    void ReplyFail(MailError::ErrorCode code, const std::string& text);

    MojObject                               m_emailId;
    MojObject                               m_inlineEmail;
    bool                                    m_haveInline;
    MojRefCountedPtr<MojServiceMessage>     m_msg;
    bool                                    m_replied;

    // Response state
    int                                     m_httpStatus;
    int                                     m_sendStatus;  // ComposeMail Status (0 = none/ok)

    MojDbClient::Signal::Slot<SendMailCommand>  m_getEmailSlot;
    MojDbClient::Signal::Slot<SendMailCommand>  m_deleteEmailSlot;
};

#endif /* SENDMAILCOMMAND_H_ */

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

#ifndef FETCHCOMMAND_H_
#define FETCHCOMMAND_H_

#include "commands/EasCommand.h"
#include "core/MojSignal.h"
#include <string>
#include <vector>

/**
 * FetchCommand - Retrieve a single attachment / inline item by FileReference
 *
 * Issues an EAS ItemOperations Fetch against the Mailbox store:
 *
 *   <ItemOperations>
 *     <Fetch>
 *       <Store>Mailbox</Store>
 *       <airsyncbase:FileReference>...</airsyncbase:FileReference>
 *       <Options/>
 *     </Fetch>
 *   </ItemOperations>
 *
 * and parses the response:
 *
 *   <ItemOperations>
 *     <Status>1</Status>
 *     <Response>
 *       <Fetch>
 *         <Status>1</Status>
 *         <airsyncbase:FileReference>...</airsyncbase:FileReference>
 *         <Properties>
 *           <airsyncbase:ContentType>image/png</airsyncbase:ContentType>
 *           <Data>BASE64...</Data>
 *         </Properties>
 *       </Fetch>
 *     </Response>
 *   </ItemOperations>
 *
 * Protocol: [MS-ASCMD] 2.2.1.10 (ItemOperations) / 2.2.3.67.1 (Fetch).
 *
 * NOTE: EasNetworkCommand transfers normally run OFF the main thread (so a Ping
 * long-poll can't starve interactive commands). This command opts OUT of that by
 * setting m_runTransferSync in its constructor: curl_easy_perform() runs inline
 * and HandleHttpResponse() runs inline too, so when Run() returns the result
 * members below are already populated. That synchronous contract is required by
 * the downloadAttachment flow (EasBusDispatcher::AttachmentDownloadOp), which
 * calls Run() and reads Succeeded()/GetData() on the very next line. The
 * completion signal (Completed) fires inline from Run() for callers that prefer a
 * slot; the command is NOT routed through the CommandManager, so it does not
 * notify the client's command listener (Complete()/Failure() are overridden to
 * only set state + fire the signal).
 */
class FetchCommand : public EasNetworkCommand
{
public:
    typedef MojSignal<FetchCommand*> CompletedSignal;

    FetchCommand(EasClient& client, const std::string& fileReference);
    virtual ~FetchCommand();

    virtual void Run();

    // Connect a slot fired when the fetch finishes (success or failure).
    void Completed(CompletedSignal::SlotRef slot) { m_completedSignal.connect(slot); }

    // Results (valid once the command has completed)
    bool Succeeded() const { return m_success; }
    int GetItemOperationsStatus() const { return m_itemOpsStatus; }
    int GetFetchStatus() const { return m_fetchStatus; }
    const std::string& GetContentType() const { return m_contentType; }
    const std::vector<unsigned char>& GetData() const { return m_data; }
    const std::string& GetFileReference() const { return m_fileReference; }
    MailError::ErrorCode GetError() const { return m_error; }
    const std::string& GetErrorText() const { return m_errorText; }

    // EasCommand overrides — do NOT forward to the CommandManager (see class
    // comment): this command is run directly by the DownloadAttachment flow.
    virtual void Complete();
    virtual void Failure(MailError::ErrorCode error, const std::string& message);

protected:
    virtual void HandleHttpResponse(int statusCode,
                                    const std::vector<unsigned char>& body);

    static MojLogger s_log;

private:
    class ResponseHandler;

    void GenerateFetchRequest(class WbxmlEncoder& encoder);
    void Finish();

    // Request
    std::string m_fileReference;

    // Response state
    int         m_itemOpsStatus;   // top-level <ItemOperations><Status>
    int         m_fetchStatus;     // per-item <Fetch><Status>
    std::string m_contentType;
    std::vector<unsigned char> m_data;

    bool                 m_success;
    bool                 m_finished;
    MailError::ErrorCode m_error;
    std::string          m_errorText;

    CompletedSignal m_completedSignal;
};

#endif /* FETCHCOMMAND_H_ */

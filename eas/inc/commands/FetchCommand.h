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
#include <utility>
#include <vector>

/**
 * FetchCommand - Retrieve one range of an attachment by its FileReference
 *
 * Issues an EAS ItemOperations Fetch against the Mailbox store:
 *
 *   <ItemOperations>
 *     <Fetch>
 *       <Store>Mailbox</Store>
 *       <airsyncbase:FileReference>...</airsyncbase:FileReference>
 *       <Options>
 *         <Range>0-1048575</Range>
 *       </Options>
 *     </Fetch>
 *   </ItemOperations>
 *
 * with the header "MS-ASAcceptMultiPart: T", and parses the response:
 *
 *   <ItemOperations>
 *     <Status>1</Status>
 *     <Response>
 *       <Fetch>
 *         <Status>1</Status>
 *         <airsyncbase:FileReference>...</airsyncbase:FileReference>
 *         <Properties>
 *           <Range>0-1048575</Range>
 *           <Total>14341306</Total>
 *           <airsyncbase:ContentType>image/png</airsyncbase:ContentType>
 *           <Part>1</Part>
 *         </Properties>
 *       </Fetch>
 *     </Response>
 *   </ItemOperations>
 *
 * Protocol: [MS-ASCMD] 2.2.1.10 (ItemOperations), 2.2.3.67.1 (Fetch),
 * 2.2.3.143.1 (Range); [MS-ASHTTP] 2.2.2.1.1 (the multipart response).
 *
 * Why a range: a server gives only so much in one answer. Exchange Online
 * answers a Fetch for more than about 8 MB, which is what a Fetch without a
 * Range asks for when the attachment is larger, with Fetch status 11 ("the
 * requested data size is too large"). So an attachment is fetched a range at
 * a time, and the caller asks for the next range until it has Total bytes:
 * see NextRange().
 *
 * Why multipart: in a WBXML answer the bytes come as base64 text in <Data>,
 * a third larger on the wire. An answer of type
 * application/vnd.ms-sync.multipart is the WBXML document followed by the
 * bytes as they are, with <Part> in the place of <Data>:
 *
 *   int32  number of parts            (all integers little endian)
 *   int32  offset, int32 length       once for each part, from the start
 *   ...    part 0: the WBXML document
 *   ...    part 1: the bytes <Part>1</Part> refers to
 *
 * A server that does not know the header answers in WBXML with <Data>, and
 * that is read as before.
 *
 * The transfer runs on a worker thread, like that of every other command, and
 * the answer is handled on the main loop: connect a slot with Completed()
 * before Run(). The command is NOT routed through the CommandManager, so it
 * does not notify the client's command listener (Complete()/Failure() are
 * overridden to only set state and fire the signal). One command fetches the
 * ranges of one attachment, one after the other: NextRange() and Run() again,
 * also from the slot.
 */
class FetchCommand : public EasNetworkCommand
{
public:
    typedef MojSignal<FetchCommand*> CompletedSignal;

    // What one request asks for. Exchange Online gives 8 MiB and refuses
    // 10 MiB; this is well under it, and small enough for a caller to see the
    // download move.
    static const size_t kRangeBytes = 1024 * 1024;

    FetchCommand(EasClient& client, const std::string& fileReference);
    virtual ~FetchCommand();

    // Fetch the range set with NextRange(), the first kRangeBytes when it was
    // not called.
    virtual void Run();

    // The range the next Run() asks for: length bytes from offset.
    void NextRange(MojUInt64 offset, size_t length = kRangeBytes);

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

    // The range asked for.
    MojUInt64 GetOffset() const { return m_offset; }
    size_t GetLength() const { return m_length; }
    // The server said which range its data is (<Range>): GetData() starts at
    // GetRangeStart(). Without one the data is the whole attachment.
    bool HasRange() const { return m_hasRange; }
    MojUInt64 GetRangeStart() const { return m_rangeStart; }
    // The server said how large the attachment is (<Total>).
    bool HasTotal() const { return m_hasTotal; }
    MojUInt64 GetTotal() const { return m_total; }

    // A range may take longer than a request and its answer do elsewhere: it
    // is a megabyte, also on a slow cellular connection.
    virtual long GetTransferTimeoutSeconds() const { return 120; }

    // EasCommand overrides — do NOT forward to the CommandManager (see class
    // comment): this command is run directly by the DownloadAttachment flow.
    virtual void Complete();
    virtual void Failure(MailError::ErrorCode error, const std::string& message);

protected:
    virtual void SetRequestHeaders(std::vector<std::string>& headers);
    virtual void HandleHttpResponse(int statusCode,
                                    const std::vector<unsigned char>& body);

    static MojLogger s_log;

private:
    class ResponseHandler;

    void GenerateFetchRequest(class WbxmlEncoder& encoder);
    bool ResponseIsMultipart() const;
    // The WBXML document of the answer and, for a multipart answer, where its
    // other parts are. False when the body is not what it says it is.
    bool SplitMultipart(const std::vector<unsigned char>& body,
                        std::vector<std::pair<size_t, size_t> >& parts) const;
    void Finish();

    // Request
    std::string m_fileReference;
    MojUInt64   m_offset;
    size_t      m_length;

    // Response state
    int         m_itemOpsStatus;   // top-level <ItemOperations><Status>
    int         m_fetchStatus;     // per-item <Fetch><Status>
    std::string m_contentType;
    std::vector<unsigned char> m_data;
    bool        m_hasRange;
    MojUInt64   m_rangeStart;
    bool        m_hasTotal;
    MojUInt64   m_total;
    int         m_part;            // <Part>: which part has the data; -1 for none

    bool                 m_success;
    bool                 m_finished;
    MailError::ErrorCode m_error;
    std::string          m_errorText;

    CompletedSignal m_completedSignal;
};

#endif /* FETCHCOMMAND_H_ */

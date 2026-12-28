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

#include "commands/FetchCommand.h"
#include "EasClient.h"
#include "wbxml/WbxmlEncoder.h"
#include "wbxml/WbxmlParser.h"
#include "wbxml/EasTagCode.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

MojLogger FetchCommand::s_log("com.palm.eas.command.fetch");

namespace {

// Standard base64 decoder (RFC 4648, with '+'/'/' and '=' padding). Whitespace
// and any other non-alphabet byte is skipped, which tolerates the line wrapping
// Exchange sometimes inserts in the <Data> element. A dedicated decoder lives
// here rather than reusing common/'s Base64DecoderOutputStream (a glib-backed
// ChainedOutputStream that needs a full OutputStream sink) or EasOAuth's
// Base64UrlDecode (base64URL, '-'/'_', no padding — the wrong alphabet for EAS
// ItemOperations Data, which is standard base64).
int Base64Value(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;  // not a base64 symbol (whitespace, '=', etc.)
}

std::vector<unsigned char> Base64Decode(const std::string& in)
{
    std::vector<unsigned char> out;
    out.reserve((in.length() / 4) * 3 + 3);

    // Unsigned: the bits already written out are never cleared, they are
    // shifted out of the top, which a signed int may not do (it overflowed
    // from the sixth symbol on).
    unsigned int accum = 0;
    int bits = 0;
    for (size_t i = 0; i < in.length(); ++i) {
        int v = Base64Value(static_cast<unsigned char>(in[i]));
        if (v < 0) {
            continue;  // skip whitespace / padding / stray bytes
        }
        accum = (accum << 6) | static_cast<unsigned int>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<unsigned char>((accum >> bits) & 0xFF));
        }
    }
    return out;
}

} // namespace

/**
 * Parses the ItemOperations Fetch response. We only care about one Fetch item:
 * its Status, the airsyncbase:ContentType and the (base64) Data under Properties.
 */
class FetchCommand::ResponseHandler : public WbxmlContentHandler
{
public:
    ResponseHandler(FetchCommand& cmd)
        : m_cmd(cmd)
        , m_inResponse(false)
        , m_inFetch(false)
        , m_inProperties(false)
        , m_currentTag(0)
    {
    }

    void StartElement(EasTagCode::EasTag tag)
    {
        m_currentTag = tag;
        switch (tag) {
            case EasTagCode::ItemOperations_Response:
                m_inResponse = true;
                break;
            case EasTagCode::ItemOperations_Fetch:
                m_inFetch = true;
                break;
            case EasTagCode::ItemOperations_Properties:
                m_inProperties = true;
                break;
            default:
                break;
        }
    }

    void EndElement(EasTagCode::EasTag tag)
    {
        switch (tag) {
            case EasTagCode::ItemOperations_Response:
                m_inResponse = false;
                break;
            case EasTagCode::ItemOperations_Fetch:
                m_inFetch = false;
                break;
            case EasTagCode::ItemOperations_Properties:
                m_inProperties = false;
                break;
            default:
                break;
        }
        m_currentTag = 0;
    }

    void Text(const std::string& text)
    {
        switch (m_currentTag) {
            case EasTagCode::ItemOperations_Status:
                // Top-level status appears outside <Response>; the per-Fetch
                // status appears inside it. Keep them apart.
                if (m_inFetch) {
                    m_cmd.m_fetchStatus = atoi(text.c_str());
                } else if (!m_inResponse) {
                    m_cmd.m_itemOpsStatus = atoi(text.c_str());
                }
                break;
            case EasTagCode::AirSyncBase_ContentType:
                if (m_inProperties) {
                    m_cmd.m_contentType = text;
                }
                break;
            case EasTagCode::ItemOperations_Data:
                if (m_inProperties) {
                    // Exchange usually encodes Data as a base64 inline string.
                    std::vector<unsigned char> decoded = Base64Decode(text);
                    m_cmd.m_data.insert(m_cmd.m_data.end(), decoded.begin(), decoded.end());
                }
                break;
            default:
                break;
        }
    }

    void OpaqueData(const std::vector<unsigned char>& data)
    {
        // Some servers send <Data> as opaque (already-decoded) bytes rather than a
        // base64 inline string; take those verbatim.
        if (m_inProperties && m_currentTag == EasTagCode::ItemOperations_Data) {
            m_cmd.m_data.insert(m_cmd.m_data.end(), data.begin(), data.end());
        }
    }

private:
    FetchCommand&       m_cmd;
    bool                m_inResponse;
    bool                m_inFetch;
    bool                m_inProperties;
    EasTagCode::EasTag  m_currentTag;
};

FetchCommand::FetchCommand(EasClient& client, const std::string& fileReference)
    : EasNetworkCommand(client, EasCommandType::ItemOperations)
    , m_fileReference(fileReference)
    , m_itemOpsStatus(0)
    , m_fetchStatus(0)
    , m_success(false)
    , m_finished(false)
    , m_error(MailError::NONE)
    , m_completedSignal(this)
{
    // The downloadAttachment flow (EasBusDispatcher::AttachmentDownloadOp) runs
    // this command directly — fetch->Run() then reads Succeeded()/GetData() on the
    // next line — so its transfer MUST stay synchronous. Keep it on the main
    // thread; the ping is what needed to move off it. (This is a short, user-
    // initiated foreground fetch, not the long-poll that caused the starvation.)
    m_runTransferSync = true;
}

FetchCommand::~FetchCommand()
{
}

void FetchCommand::Run()
{
    MojLogInfo(s_log, "Running ItemOperations Fetch for FileReference: %s",
               m_fileReference.c_str());
    m_running = true;
    m_success = false;
    m_finished = false;
    m_itemOpsStatus = 0;
    m_fetchStatus = 0;
    m_contentType.clear();
    m_data.clear();

    WbxmlEncoder encoder;
    GenerateFetchRequest(encoder);

    // Synchronous (see class comment); HandleHttpResponse() runs inline and sets
    // the result members before this returns.
    SendRequest(encoder.GetWbxml());
}

void FetchCommand::GenerateFetchRequest(WbxmlEncoder& encoder)
{
    // <ItemOperations>
    //   <Fetch>
    //     <Store>Mailbox</Store>
    //     <airsyncbase:FileReference>...</airsyncbase:FileReference>
    //   </Fetch>
    // </ItemOperations>
    //
    // <Options> is optional and only needed for a partial/ranged fetch or a
    // BodyPreference; for a whole-attachment download it is omitted (an empty
    // <Options/> container can trip strict server-side schema validation).
    encoder.StartTag(EasTagCode::ItemOperations_ItemOperations);
    encoder.StartTag(EasTagCode::ItemOperations_Fetch);

    encoder.Text(EasTagCode::ItemOperations_Store, std::string("Mailbox"));
    encoder.Text(EasTagCode::AirSyncBase_FileReference, m_fileReference);

    encoder.EndTag(EasTagCode::ItemOperations_Fetch);
    encoder.EndTag(EasTagCode::ItemOperations_ItemOperations);
}

void FetchCommand::HandleHttpResponse(int statusCode,
                                      const std::vector<unsigned char>& body)
{
    MojLogInfo(s_log, "Fetch HTTP response: %d, body size: %zu",
               statusCode, body.size());

    if (statusCode == 401) {
        Failure(MailError::BAD_USERNAME_OR_PASSWORD, "Authentication failed");
        return;
    }
    if (statusCode != 200) {
        char msg[64];
        snprintf(msg, sizeof(msg), "Fetch failed with HTTP %d", statusCode);
        Failure(MailError::INTERNAL_ERROR, msg);
        return;
    }
    if (body.empty()) {
        Failure(MailError::INTERNAL_ERROR, "Empty Fetch response");
        return;
    }

    ResponseHandler handler(*this);
    WbxmlParser parser(handler);
    if (!parser.HandleInput(reinterpret_cast<const char*>(body.data()),
                            static_cast<unsigned int>(body.size()))) {
        Failure(MailError::INTERNAL_ERROR, "Failed to parse Fetch response");
        return;
    }

    MojLogInfo(s_log, "Fetch parsed: itemOpsStatus=%d fetchStatus=%d contentType=%s dataBytes=%zu",
               m_itemOpsStatus, m_fetchStatus, m_contentType.c_str(), m_data.size());

    // ItemOperations status 1 = success at the command level; the per-Fetch
    // status (also 1 for success) is what reports whether this item was found.
    bool itemOpsOk = (m_itemOpsStatus == 0 || m_itemOpsStatus == 1);
    bool fetchOk = (m_fetchStatus == 0 || m_fetchStatus == 1);

    if (!itemOpsOk || !fetchOk) {
        char msg[96];
        snprintf(msg, sizeof(msg),
                 "Fetch rejected (ItemOperations status %d, Fetch status %d)",
                 m_itemOpsStatus, m_fetchStatus);
        Failure(MailError::INTERNAL_ERROR, msg);
        return;
    }

    if (m_data.empty()) {
        Failure(MailError::INTERNAL_ERROR, "Fetch returned no data");
        return;
    }

    Complete();
}

void FetchCommand::Complete()
{
    MojLogInfo(s_log, "Fetch command complete: %zu bytes", m_data.size());
    m_running = false;
    m_success = true;
    Finish();
}

void FetchCommand::Failure(MailError::ErrorCode error, const std::string& message)
{
    MojLogError(s_log, "Fetch command failed: %s (error %d)", message.c_str(), error);
    m_running = false;
    m_success = false;
    m_error = error;
    m_errorText = message;
    Finish();
}

void FetchCommand::Finish()
{
    if (m_finished) {
        return;
    }
    m_finished = true;
    // Fire the completion signal (no-op if nobody connected a slot). Callers that
    // run the command synchronously simply read Succeeded()/GetData() afterwards.
    m_completedSignal.fire(this);
}

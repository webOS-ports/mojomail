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
#include <strings.h>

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

// A decimal number and nothing else, as <Total> and the two ends of <Range>
// are. False for anything a server should not have sent.
bool ParseNumber(const std::string& text, MojUInt64& value)
{
    if (text.empty() || text.length() > 19) {
        return false;  // 19 digits always fit
    }
    MojUInt64 v = 0;
    for (size_t i = 0; i < text.length(); ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
        v = v * 10 + static_cast<MojUInt64>(text[i] - '0');
    }
    value = v;
    return true;
}

// The first byte of "first-last".
bool ParseRangeStart(const std::string& text, MojUInt64& start)
{
    const size_t dash = text.find('-');
    MojUInt64 last = 0;
    return dash != std::string::npos
        && ParseNumber(text.substr(0, dash), start)
        && ParseNumber(text.substr(dash + 1), last)
        && last >= start;
}

// A little endian int32 of a multipart answer's header.
size_t ReadInt32(const std::vector<unsigned char>& body, size_t at)
{
    return static_cast<size_t>(body[at])
         | (static_cast<size_t>(body[at + 1]) << 8)
         | (static_cast<size_t>(body[at + 2]) << 16)
         | (static_cast<size_t>(body[at + 3]) << 24);
}

// With their lengths: sizeof counts the NUL.
const char kContentTypeHeader[] = "content-type:";
const char kMultipartType[] = "application/vnd.ms-sync.multipart";

} // namespace

/**
 * Parses the ItemOperations Fetch response. We only care about one Fetch item:
 * its Status and, under Properties, the Range and Total, the
 * airsyncbase:ContentType and the data: as (base64) Data, or as the number of
 * the Part of a multipart answer that has it.
 */
class FetchCommand::ResponseHandler : public WbxmlContentHandler
{
public:
    ResponseHandler(FetchCommand& cmd)
        : m_cmd(cmd)
        , m_inResponse(false)
        , m_inFetch(false)
        , m_inProperties(false)
        , m_badNumber(false)
        , m_currentTag(0)
    {
    }

    // A Range, Total or Part that is not what the protocol says it is.
    bool BadNumber() const { return m_badNumber; }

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
            case EasTagCode::ItemOperations_Range:
                if (m_inProperties) {
                    m_cmd.m_hasRange = ParseRangeStart(text, m_cmd.m_rangeStart);
                    m_badNumber = m_badNumber || !m_cmd.m_hasRange;
                }
                break;
            case EasTagCode::ItemOperations_Total:
                if (m_inProperties) {
                    m_cmd.m_hasTotal = ParseNumber(text, m_cmd.m_total);
                    m_badNumber = m_badNumber || !m_cmd.m_hasTotal;
                }
                break;
            case EasTagCode::ItemOperations_Part:
                if (m_inProperties) {
                    MojUInt64 part = 0;
                    if (ParseNumber(text, part) && part >= 1 && part <= 0xFFFF) {
                        m_cmd.m_part = static_cast<int>(part);
                    } else {
                        m_badNumber = true;
                    }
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
    bool                m_badNumber;
    EasTagCode::EasTag  m_currentTag;
};

FetchCommand::FetchCommand(EasClient& client, const std::string& fileReference)
    : EasNetworkCommand(client, EasCommandType::ItemOperations)
    , m_fileReference(fileReference)
    , m_offset(0)
    , m_length(kRangeBytes)
    , m_itemOpsStatus(0)
    , m_fetchStatus(0)
    , m_hasRange(false)
    , m_rangeStart(0)
    , m_hasTotal(false)
    , m_total(0)
    , m_part(-1)
    , m_success(false)
    , m_finished(false)
    , m_error(MailError::NONE)
    , m_completedSignal(this)
{
}

FetchCommand::~FetchCommand()
{
}

void FetchCommand::NextRange(MojUInt64 offset, size_t length)
{
    m_offset = offset;
    m_length = length > 0 ? length : kRangeBytes;
}

void FetchCommand::Run()
{
    MojLogInfo(s_log, "Running ItemOperations Fetch for FileReference: %s, %zu bytes from %llu",
               m_fileReference.c_str(), m_length, m_offset);
    m_running = true;
    m_success = false;
    m_finished = false;
    m_itemOpsStatus = 0;
    m_fetchStatus = 0;
    m_contentType.clear();
    m_data.clear();
    m_hasRange = false;
    m_rangeStart = 0;
    m_hasTotal = false;
    m_total = 0;
    m_part = -1;
    m_error = MailError::NONE;
    m_errorText.clear();

    WbxmlEncoder encoder;
    GenerateFetchRequest(encoder);

    // The transfer runs on a worker thread; HandleHttpResponse() runs on the
    // main loop later and fires the completion signal.
    SendRequest(encoder.GetWbxml());
}

void FetchCommand::GenerateFetchRequest(WbxmlEncoder& encoder)
{
    // <ItemOperations>
    //   <Fetch>
    //     <Store>Mailbox</Store>
    //     <airsyncbase:FileReference>...</airsyncbase:FileReference>
    //     <Options>
    //       <Range>first-last</Range>
    //     </Options>
    //   </Fetch>
    // </ItemOperations>
    //
    // The range is in bytes, both ends included. Its end may lie beyond the
    // attachment's (the server then gives what there is); its start may not.
    char range[48];
    snprintf(range, sizeof(range), "%llu-%llu", m_offset, m_offset + m_length - 1);

    encoder.StartTag(EasTagCode::ItemOperations_ItemOperations);
    encoder.StartTag(EasTagCode::ItemOperations_Fetch);

    encoder.Text(EasTagCode::ItemOperations_Store, std::string("Mailbox"));
    encoder.Text(EasTagCode::AirSyncBase_FileReference, m_fileReference);
    encoder.StartTag(EasTagCode::ItemOperations_Options);
    encoder.Text(EasTagCode::ItemOperations_Range, std::string(range));
    encoder.EndTag(EasTagCode::ItemOperations_Options);

    encoder.EndTag(EasTagCode::ItemOperations_Fetch);
    encoder.EndTag(EasTagCode::ItemOperations_ItemOperations);
}

void FetchCommand::SetRequestHeaders(std::vector<std::string>& headers)
{
    EasNetworkCommand::SetRequestHeaders(headers);
    // The bytes as they are, after the WBXML document, not as base64 in it.
    headers.push_back("MS-ASAcceptMultiPart: T");
}

bool FetchCommand::ResponseIsMultipart() const
{
    // The last Content-Type counts: the headers of an answer that came after a
    // "100 Continue" or through a proxy are all in the list.
    bool multipart = false;
    const size_t nameLength = sizeof(kContentTypeHeader) - 1;
    for (size_t i = 0; i < m_responseHeaders.size(); ++i) {
        const std::string& header = m_responseHeaders[i];
        if (strncasecmp(header.c_str(), kContentTypeHeader, nameLength) == 0) {
            size_t value = header.find_first_not_of(" \t", nameLength);
            multipart = value != std::string::npos
                && strncasecmp(header.c_str() + value, kMultipartType, sizeof(kMultipartType) - 1) == 0;
        }
    }
    return multipart;
}

bool FetchCommand::SplitMultipart(const std::vector<unsigned char>& body,
                                  std::vector<std::pair<size_t, size_t> >& parts) const
{
    // The number of parts, then offset and length of each: all from the
    // server, so nothing is believed that does not lie within the body.
    if (body.size() < 4) {
        return false;
    }
    const size_t count = ReadInt32(body, 0);
    if (count < 1 || count > (body.size() - 4) / 8) {
        return false;
    }
    const size_t headerEnd = 4 + count * 8;
    for (size_t i = 0; i < count; ++i) {
        const size_t offset = ReadInt32(body, 4 + i * 8);
        const size_t length = ReadInt32(body, 8 + i * 8);
        if (offset < headerEnd || offset > body.size() || length > body.size() - offset) {
            return false;
        }
        parts.push_back(std::make_pair(offset, length));
    }
    return true;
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

    // The WBXML document is the whole body, or the first part of a multipart
    // one.
    const bool multipart = ResponseIsMultipart();
    std::vector<std::pair<size_t, size_t> > parts;
    if (multipart) {
        if (!SplitMultipart(body, parts)) {
            Failure(MailError::INTERNAL_ERROR, "Failed to parse multipart Fetch response");
            return;
        }
    } else {
        parts.push_back(std::make_pair(static_cast<size_t>(0), body.size()));
    }

    ResponseHandler handler(*this);
    WbxmlParser parser(handler);
    if (parts[0].second == 0
        || !parser.HandleInput(reinterpret_cast<const char*>(body.data() + parts[0].first),
                               static_cast<unsigned int>(parts[0].second))) {
        Failure(MailError::INTERNAL_ERROR, "Failed to parse Fetch response");
        return;
    }

    MojLogInfo(s_log, "Fetch parsed: itemOpsStatus=%d fetchStatus=%d contentType=%s dataBytes=%zu part=%d",
               m_itemOpsStatus, m_fetchStatus, m_contentType.c_str(), m_data.size(), m_part);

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

    if (handler.BadNumber()) {
        Failure(MailError::INTERNAL_ERROR, "Fetch response has a malformed Range, Total or Part");
        return;
    }

    if (m_part >= 0) {
        // <Part>: the data is that part of the body, as it is.
        if (!multipart || static_cast<size_t>(m_part) >= parts.size()) {
            Failure(MailError::INTERNAL_ERROR, "Fetch response refers to a part it does not have");
            return;
        }
        const unsigned char* first = body.data() + parts[m_part].first;
        m_data.assign(first, first + parts[m_part].second);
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

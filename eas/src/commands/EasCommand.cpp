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

#include "commands/EasCommand.h"
#include "EasClient.h"
#include "wbxml/WbxmlEncoder.h"
#include "wbxml/WbxmlParser.h"
#include <curl/curl.h>

MojLogger EasCommand::s_log("com.palm.eas.command");

const std::string EasCommand::UNKNOWN_COMMAND_TYPE = "UnknownCommand";

// Command type names (matches binary's commandTypeNames array)
static const char* s_commandTypeNames[] = {
    "Unknown",
    "Sync",
    "SendMail",
    "SmartForward",
    "SmartReply",
    "GetAttachment",
    "FolderSync",
    "FolderCreate",
    "FolderDelete",
    "FolderUpdate",
    "MoveItems",
    "GetItemEstimate",
    "MeetingResponse",
    "Search",
    "Settings",
    "Ping",
    "ItemOperations",
    "Provision",
    "ResolveRecipients",
    "ValidateCert",
    "Options"
};

EasCommand::EasCommand(EasClient& client, EasCommandType::Type type, Priority priority)
    : Command(client, priority)
    , m_client(client)
    , m_commandType(type)
    , m_log(s_log)
    , m_running(false)
    , m_cancelled(false)
    , m_completed(false)
    , m_contentType("application/vnd.ms-sync.wbxml")
{
}

std::string EasCommand::Describe() const
{
    return GetCommandName();
}

EasCommand::~EasCommand()
{
}

std::string EasCommand::GetCommandName() const
{
    int typeIndex = static_cast<int>(m_commandType);
    if (typeIndex >= 0 && typeIndex < sizeof(s_commandTypeNames) / sizeof(s_commandTypeNames[0])) {
        return s_commandTypeNames[typeIndex];
    }
    return UNKNOWN_COMMAND_TYPE;
}

void EasCommand::Cancel()
{
    MojLogInfo(m_log, "Cancelling command: %s", GetCommandName().c_str());
    m_cancelled = true;
}

void EasCommand::Complete()
{
    // Idempotent: a command is handed back to the CommandManager exactly once.
    // Guards against Failure()->Complete() followed by a subclass's own explicit
    // Complete() (e.g. GalSearchCommand), and any other double-release path.
    if (m_completed) {
        return;
    }
    m_completed = true;
    MojLogInfo(m_log, "Command complete: %s", GetCommandName().c_str());
    m_running = false;
    Command::Complete();  // Calls listener's CommandComplete
}

void EasCommand::Failure(MailError::ErrorCode error, const std::string& message)
{
    MojLogError(m_log, "Command failed: %s - %s (error %d)",
                GetCommandName().c_str(), message.c_str(), error);
    m_running = false;
    // A failed command is finished, so release it from the CommandManager to free
    // its active slot. Without this, every Sync/FolderSync/Ping/Options/Provision
    // that called the base Failure() (they do not override it) stayed in the
    // manager's active list forever: the manager caps concurrency at 10, so after
    // ~10 accumulated failures (transient sync errors, invalid sync keys, ping
    // drops over a long session) every slot was leaked and the client wedged in
    // State_Syncing with no transfer in flight, stranding all queued commands -
    // searchGal, sendMail, etc. - which never dispatched. Complete() is idempotent,
    // so GalSearchCommand/anyone that already calls Complete() after Failure() is
    // unaffected. This also lets CommandComplete() see active==0 and advance the
    // state machine (Syncing -> Idle -> StartPing) instead of staying Syncing.
    Complete();
}

void EasCommand::HandleHttpResponse(int statusCode, const std::vector<unsigned char>& body)
{
    // Default implementation - subclasses should override
    (void)statusCode;
    (void)body;
}

std::string EasCommand::BuildRequestUrl(const std::string& command)
{
    // Build EAS command URL:
    // https://server/Microsoft-Server-ActiveSync?Cmd=<command>&User=<user>&DeviceId=<id>&DeviceType=<type>

    std::string url;

    if (m_client.GetAccount()) {
        boost::shared_ptr<EasAccount> account = m_client.GetAccount();
        url = account->GetServerUrl();

        // Ensure URL ends with /Microsoft-Server-ActiveSync
        if (url.find("/Microsoft-Server-ActiveSync") == std::string::npos) {
            if (url[url.length() - 1] != '/') {
                url += "/";
            }
            url += "Microsoft-Server-ActiveSync";
        }

        // Add query parameters
        url += "?Cmd=" + command;
        url += "&User=" + account->GetUsername();
        url += "&DeviceId=" + account->GetDeviceId();
        url += "&DeviceType=" + account->GetDeviceType();
    }

    return url;
}

void EasCommand::SetRequestHeaders(std::vector<std::string>& headers)
{
    // Set common EAS headers
    headers.push_back("Content-Type: " + m_contentType);

    // Protocol version
    if (!m_client.GetProtocolVersion().empty()) {
        headers.push_back("MS-ASProtocolVersion: " + m_client.GetProtocolVersion());
    }

    // Policy key (if we have one)
    if (!m_client.GetPolicyKey().empty()) {
        headers.push_back("X-MS-PolicyKey: " + m_client.GetPolicyKey());
    }

    // User agent
    headers.push_back("User-Agent: TouchPad/1.0");
}

// ============================================================================
// EasNetworkCommand implementation
// ============================================================================

// ----------------------------------------------------------------------------
// Off-main-thread HTTP transfer plumbing
//
// The glib main loop dispatches every command (CommandManager::RunCommands via
// g_idle). Running curl_easy_perform() inline on that thread meant the EAS Ping
// long-poll (heartbeat ~8-9 min) held the main loop for almost its entire life,
// starving every queued interactive command (searchGal, sendMail, move/delete,
// sync, folderSync, provision). The fix: run ONLY curl_easy_perform() on a
// bounded worker pool, and marshal the result back to the main thread with
// g_idle_add so all response handling (HandleHttpResponse/HandleHttpError ->
// db8/luna/command-graph) still runs single-threaded on the main loop.
//
// Thread-safety contract:
//   * Each in-flight request owns its own CURL* (curl_easy_init per call) — a
//     handle is never shared across threads. curl_global_init() ran once at
//     startup (EasServiceApp::main), so per-thread curl_easy_* is safe.
//   * The worker touches ONLY libcurl + this command's own write/header buffers
//     (m_responseBody/m_responseHeaders), which the main thread does not read
//     until the worker has posted completion. No Mojo/luna/db8/glib-main calls
//     on the worker.
//   * The command is kept alive across the hop by a MojRefCountedPtr held in the
//     Transfer; the ref is dropped on the main thread in TransferComplete.
//   * MojRefCounted uses an atomic refcount, so the retain/release are safe even
//     though we only touch them on the main thread here.
//   * The command only refers to its EasClient; the Transfer holds a reference
//     to that too, so a completion that arrives after the dispatcher let go of
//     the client (account deleted, service closing) still finds it.
//   * A transfer is stopped early with AbortTransfer(): an atomic flag the
//     worker reads in libcurl's progress callback. Nothing else is shared.
//   * The Transfer changes hands twice, through glib (g_thread_pool_push() to
//     the worker, g_idle_add() back). Each side also marks the hand-over in
//     Transfer::stage, an atomic, and the other reads it before it touches
//     anything. glib's own locking already orders the two; the atomic states
//     that order in the language's terms, where ThreadSanitizer can see it
//     (glib's futex-based mutexes are invisible to it), so that a real race on
//     a command's buffers is not lost among false ones.
// ----------------------------------------------------------------------------

GThreadPool* EasNetworkCommand::s_httpPool = NULL;

// Per-request state carried main-thread -> worker -> main-thread. Built and
// destroyed on the main thread; the worker only reads curl/headers and writes
// result/httpCode.
struct EasNetworkCommand::Transfer
{
    MojRefCountedPtr<EasClient>         client;   // the command refers to it, so it stays too
    MojRefCountedPtr<EasNetworkCommand> command;  // keeps the command alive across the hop
    CURL*               curl;
    struct curl_slist*  headers;
    CURLcode            result;
    long                httpCode;
    // Who has the Transfer: see the thread-safety contract above.
    enum Stage : unsigned char { OnMainThread, WithWorker, BackOnMainThread };
    std::atomic<int>    stage;

    Transfer(EasClient& owner, EasNetworkCommand* cmd, CURL* handle, struct curl_slist* list)
    : client(&owner), command(cmd), curl(handle), headers(list),
      result(CURLE_OK), httpCode(0), stage(OnMainThread) {}
};

namespace {
// Bounded worker pool sized to the CommandManager's max concurrency
// (EasClient constructs CommandManager(10, true)), so we never run more parallel
// transfers than the manager would ever dispatch.
const int kEasHttpMaxThreads = 10;
}

// WORKER THREAD: libcurl only — see the thread-safety contract above.
void EasNetworkCommand::TransferWorker(gpointer data, gpointer userData)
{
    (void)userData;
    Transfer* t = static_cast<Transfer*>(data);
    // Always true: the main thread hands over before it pushes. Were it not,
    // the transfer is not run, and still handed back to be cleaned up.
    if (t->stage.load(std::memory_order_acquire) == Transfer::WithWorker) {
        t->result = curl_easy_perform(t->curl);
        t->httpCode = 0;
        curl_easy_getinfo(t->curl, CURLINFO_RESPONSE_CODE, &t->httpCode);
    } else {
        t->result = CURLE_FAILED_INIT;
    }
    t->stage.store(Transfer::BackOnMainThread, std::memory_order_release);

    // Hand the result back to the main loop. g_idle_add is safe to call from a
    // non-main thread (it attaches a source to the default main context, which is
    // internally locked). Do NOT touch the command/curl state after this.
    g_idle_add(&EasNetworkCommand::TransferComplete, t);
}

// MAIN THREAD: clean up curl, then dispatch the result into the command graph.
gboolean EasNetworkCommand::TransferComplete(gpointer data)
{
    Transfer* t = static_cast<Transfer*>(data);
    // Always true: the worker hands back before it posts this.
    const bool handedBack = t->stage.load(std::memory_order_acquire) == Transfer::BackOnMainThread;

    CURLcode result = handedBack ? t->result : CURLE_FAILED_INIT;
    long     httpCode = handedBack ? t->httpCode : 0;

    if (t->headers) {
        curl_slist_free_all(t->headers);
    }
    if (t->curl) {
        curl_easy_cleanup(t->curl);
    }

    // Hold a local ref so the command survives OnTransferComplete even if that
    // drops the last external reference (e.g. Complete() -> CommandManager
    // cleanup); then release by letting `command` go out of scope. The client
    // is declared first, so it goes last: after the command that refers to it.
    MojRefCountedPtr<EasClient> client = t->client;
    MojRefCountedPtr<EasNetworkCommand> command = t->command;
    delete t;

    if (command.get()) {
        command->OnTransferComplete(result, httpCode);
    }
    return FALSE;  // one-shot idle source
}

// WORKER THREAD (or the main thread for an inline transfer).
int EasNetworkCommand::ProgressCallback(void* userp, curl_off_t dltotal, curl_off_t dlnow,
                                        curl_off_t ultotal, curl_off_t ulnow)
{
    (void)dltotal; (void)dlnow; (void)ultotal; (void)ulnow;
    const EasNetworkCommand* cmd = static_cast<const EasNetworkCommand*>(userp);
    return cmd->m_abortTransfer.load() ? 1 : 0;
}

void EasNetworkCommand::AbortTransfer()
{
    m_abortTransfer.store(true);
}

void EasNetworkCommand::Cancel()
{
    EasCommand::Cancel();
    AbortTransfer();
}

void EasNetworkCommand::HandleTransferAborted()
{
    Failure(MailError::CONNECTION_FAILED, "Request cancelled");
}

void EasNetworkCommand::PerformTransferAsync(CURL* curl, struct curl_slist* ownedHeaders)
{
    // Every transfer can be stopped (see AbortTransfer()), whoever built the
    // handle: all of them come through here.
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &EasNetworkCommand::ProgressCallback);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, this);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

    // Synchronous opt-out (FetchCommand): run inline so the caller can read the
    // result on the next line, preserving the legacy contract. Everything runs on
    // the main thread here, exactly as before.
    if (m_runTransferSync) {
        CURLcode res = curl_easy_perform(curl);
        long httpCode = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
        if (ownedHeaders) {
            curl_slist_free_all(ownedHeaders);
        }
        curl_easy_cleanup(curl);
        OnTransferComplete(res, httpCode);
        return;
    }

    if (!s_httpPool) {
        // Lazily create the pool on first use (main thread only). exclusive=FALSE
        // lets glib share/reap idle worker threads from its global pool.
        GError* err = NULL;
        s_httpPool = g_thread_pool_new(&EasNetworkCommand::TransferWorker, NULL,
                                       kEasHttpMaxThreads, FALSE, &err);
        if (!s_httpPool) {
            MojLogError(m_log, "Failed to create HTTP worker pool: %s; running transfer inline",
                        err ? err->message : "unknown");
            if (err) {
                g_error_free(err);
            }
            // Degrade gracefully: run inline rather than drop the request.
            CURLcode res = curl_easy_perform(curl);
            long httpCode = 0;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
            if (ownedHeaders) {
                curl_slist_free_all(ownedHeaders);
            }
            curl_easy_cleanup(curl);
            OnTransferComplete(res, httpCode);
            return;
        }
    }

    // Holds this command and its client across the hop.
    Transfer* t = new Transfer(m_client, this, curl, ownedHeaders);
    t->stage.store(Transfer::WithWorker, std::memory_order_release);

    GError* err = NULL;
    if (!g_thread_pool_push(s_httpPool, t, &err)) {
        MojLogError(m_log, "Failed to queue HTTP transfer: %s; running inline",
                    err ? err->message : "unknown");
        if (err) {
            g_error_free(err);
        }
        // Push failed: run inline and clean up the Transfer we built.
        CURLcode res = curl_easy_perform(curl);
        long httpCode = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
        if (ownedHeaders) {
            curl_slist_free_all(ownedHeaders);
        }
        curl_easy_cleanup(curl);
        t->curl = NULL;      // already cleaned up
        t->headers = NULL;
        delete t;
        OnTransferComplete(res, httpCode);
    }
}

void EasNetworkCommand::OnTransferComplete(CURLcode result, long httpCode)
{
    if (m_abortTransfer.load()) {
        // Stopped on purpose. That wins over an answer that was complete
        // before the worker saw the request: whoever stopped the transfer has
        // moved on and does not expect the answer to be acted on.
        MojLogInfo(m_log, "Transfer of %s was cancelled", GetCommandName().c_str());
        HandleTransferAborted();
        return;
    }
    if (result != CURLE_OK) {
        MojLogError(m_log, "CURL error: %s", curl_easy_strerror(result));
        HandleHttpError(static_cast<int>(result), curl_easy_strerror(result));
        return;
    }
    HandleHttpResponse(static_cast<int>(httpCode), m_responseBody);
}

void EasNetworkCommand::ShutdownHttpTransfers()
{
    if (s_httpPool) {
        // immediate=TRUE: don't start not-yet-running transfers; wait=TRUE: block
        // until the in-flight ones return, so no worker is touching a curl handle
        // or command when the clients are torn down. Any completion those posted
        // via g_idle_add will not run once the loop stops — harmless at exit.
        g_thread_pool_free(s_httpPool, TRUE, TRUE);
        s_httpPool = NULL;
    }
}

EasNetworkCommand::EasNetworkCommand(EasClient& client, EasCommandType::Type type, Priority priority)
    : EasCommand(client, type, priority)
    , m_runTransferSync(false)
    , m_abortTransfer(false)
{
}

EasNetworkCommand::~EasNetworkCommand()
{
}

void EasNetworkCommand::Run()
{
    MojLogInfo(m_log, "Running network command: %s", GetCommandName().c_str());
    m_running = true;

    // Generate WBXML request
    WbxmlEncoder encoder;
    GenerateRequest(encoder);

    // Send request
    SendRequest(encoder.GetWbxml());
}

void EasNetworkCommand::SendRequest(const std::vector<unsigned char>& wbxml)
{
    SendRequest(wbxml, "application/vnd.ms-sync.wbxml");
}

void EasNetworkCommand::SendRequest(const std::vector<unsigned char>& wbxml,
                                    const std::string& contentType)
{
    m_contentType = contentType;
    MojLogInfo(m_log, "Sending request: %zu bytes (%s)", wbxml.size(), m_contentType.c_str());

    // Build URL
    std::string url = BuildRequestUrl(GetCommandName());
    MojLogDebug(m_log, "Request URL: %s", url.c_str());

    // Initialize CURL
    CURL* curl = curl_easy_init();
    if (!curl) {
        Failure(MailError::INTERNAL_ERROR, "Failed to initialize CURL");
        return;
    }

    // Set URL
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());

    // Set POST data. Use COPYPOSTFIELDS so libcurl owns its own copy of the body:
    // the transfer now runs on a worker thread (see PerformTransferAsync), after
    // this function has returned and the caller's WBXML buffer -- often a temporary
    // (e.g. SendRequest(encoder.GetWbxml())) -- has already been destroyed.
    // CURLOPT_POSTFIELDS does NOT copy; it would leave the worker reading freed
    // memory and the server rejects the garbage request as InvalidWBXML (Status
    // 102). POSTFIELDSIZE must be set before COPYPOSTFIELDS so the binary,
    // NUL-containing WBXML is copied by length rather than as a C string.
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)wbxml.size());
    curl_easy_setopt(curl, CURLOPT_COPYPOSTFIELDS, wbxml.data());

    // Set headers
    struct curl_slist* headers = NULL;
    std::vector<std::string> headerList;
    SetRequestHeaders(headerList);
    for (size_t i = 0; i < headerList.size(); ++i) {
        headers = curl_slist_append(headers, headerList[i].c_str());
    }
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    // Set callbacks
    m_responseBody.clear();
    m_responseHeaders.clear();
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, this);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, HeaderCallback);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, this);

    // Set authentication. ApplyCurlAuth() is THE single auth decision point
    // (Bearer when the account has an OAuth2 access token, else Basic domain\user
    // + password) — see EasAccount::ApplyCurlAuth. The old code here built its own
    // Basic-auth credentials string but never actually set CURLOPT_PASSWORD, so
    // every real sync/provision/folder-sync request was sending no password at all.
    if (m_client.GetAccount()) {
        m_client.GetAccount()->ApplyCurlAuth(curl, &headers);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    }

    // SSL options. CAINFO must be set explicitly — libcurl-as-a-library does not
    // read CURL_CA_BUNDLE/SSL_CERT_FILE (those are read by the `curl` CLI only).
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_CAINFO, "/etc/ssl/certs/ca-certificates.crt");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, GetTransferTimeoutSeconds());

    // Run the transfer off the main loop (see the plumbing block above). On
    // completion, OnTransferComplete() runs HandleHttpError/HandleHttpResponse
    // back on the main thread. Ownership of `curl` and `headers` passes to the
    // transfer, which frees them after completion.
    PerformTransferAsync(curl, headers);
}

void EasNetworkCommand::SendOptionsRequest()
{
    MojLogInfo(m_log, "Sending OPTIONS request");

    // OPTIONS doesn't send body, just checks server capabilities
    std::string url;
    if (m_client.GetAccount()) {
        url = m_client.GetAccount()->GetServerUrl();
        if (url.find("/Microsoft-Server-ActiveSync") == std::string::npos) {
            if (url[url.length() - 1] != '/') {
                url += "/";
            }
            url += "Microsoft-Server-ActiveSync";
        }
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        Failure(MailError::INTERNAL_ERROR, "Failed to initialize CURL");
        return;
    }

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "OPTIONS");

    // Set callbacks for headers
    m_responseHeaders.clear();
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, HeaderCallback);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, this);

    // Off-main-thread transfer; no header slist for this bare OPTIONS probe.
    PerformTransferAsync(curl, NULL);
}

void EasNetworkCommand::HandleHttpResponse(int statusCode,
                                           const std::vector<unsigned char>& body)
{
    MojLogInfo(m_log, "HTTP response: %d, body size: %zu", statusCode, body.size());

    if (statusCode == 200) {
        if (!body.empty()) {
            // Parse WBXML response
            // Create response handler and parse
            // ProcessResponse() will be called by subclass
        }
    } else if (statusCode == 401) {
        Failure(MailError::BAD_USERNAME_OR_PASSWORD, "Authentication failed");
    } else if (statusCode == 449) {
        // Need to provision
        MojLogInfo(m_log, "Server requires provisioning");
        // m_client.SetState(EasClient::State_NeedsProvision);
    } else {
        char msg[64];
        snprintf(msg, sizeof(msg), "HTTP error %d", statusCode);
        Failure(MailError::INTERNAL_ERROR, msg);
    }
}

void EasNetworkCommand::HandleHttpError(int errorCode, const std::string& message)
{
    MojLogError(m_log, "HTTP error: %d - %s", errorCode, message.c_str());
    Failure(MailError::CONNECTION_FAILED, message);
}

size_t EasNetworkCommand::WriteCallback(void* contents, size_t size, size_t nmemb, void* userp)
{
    size_t totalSize = size * nmemb;
    EasNetworkCommand* cmd = static_cast<EasNetworkCommand*>(userp);

    const unsigned char* data = static_cast<const unsigned char*>(contents);
    cmd->m_responseBody.insert(cmd->m_responseBody.end(), data, data + totalSize);

    return totalSize;
}

size_t EasNetworkCommand::HeaderCallback(char* buffer, size_t size, size_t nitems, void* userp)
{
    size_t totalSize = size * nitems;
    EasNetworkCommand* cmd = static_cast<EasNetworkCommand*>(userp);

    std::string header(buffer, totalSize);
    // Remove trailing newlines
    while (!header.empty() && (header[header.length()-1] == '\r' || header[header.length()-1] == '\n')) {
        header.erase(header.length()-1);
    }

    if (!header.empty()) {
        cmd->m_responseHeaders.push_back(header);
    }

    return totalSize;
}

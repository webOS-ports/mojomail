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

#ifndef EASCOMMAND_H_
#define EASCOMMAND_H_

#include "core/MojObject.h"
#include "core/MojLog.h"
#include "core/MojSignal.h"
#include "client/Command.h"
#include "CommonErrors.h"
#include "EasCoreDefs.h"
#include <glib.h>
#include <curl/curl.h>
#include <atomic>
#include <string>
#include <vector>

class EasClient;

/**
 * EasCommand - Base class for all EAS commands
 *
 * Provides common functionality for sending HTTP requests to
 * Exchange server and processing WBXML responses.
 * Inherits from Command for compatibility with CommandManager.
 */
class EasCommand : public Command
{
public:
    static const std::string UNKNOWN_COMMAND_TYPE;

    EasCommand(EasClient& client, EasCommandType::Type type, Priority priority = NormalPriority);
    virtual ~EasCommand();

    // Command interface (inherited from Command)
    virtual void Run() = 0;
    virtual void Cancel();
    virtual void Complete();
    virtual void Failure(MailError::ErrorCode error, const std::string& message);

    // Override Describe from Command
    virtual std::string Describe() const;

    // Command info
    EasCommandType::Type GetCommandType() const { return m_commandType; }
    std::string GetCommandName() const;
    bool IsRunning() const { return m_running; }

    // Client access
    EasClient& GetClient() { return m_client; }

protected:
    // HTTP request building
    std::string BuildRequestUrl(const std::string& command);
    void SetRequestHeaders(std::vector<std::string>& headers);

    // Response handling
    virtual void HandleHttpResponse(int statusCode,
                                    const std::vector<unsigned char>& body);

    // WBXML helpers
    std::vector<unsigned char> GenerateWbxml();
    bool ParseWbxmlResponse(const std::vector<unsigned char>& data);

    // Subclass callbacks
    virtual void GenerateRequest(class WbxmlEncoder& encoder) {}
    virtual void ProcessResponse(class WbxmlParser& parser) {}

    static MojLogger s_log;

    EasClient&      m_client;
    EasCommandType::Type  m_commandType;
    MojLogger&      m_log;
    bool            m_running;
    bool            m_cancelled;
    // Set once the command has been handed back to the CommandManager (via
    // Complete()). Makes Complete() idempotent so Failure()->Complete() and an
    // explicit Complete() in a subclass can't double-release the command.
    bool            m_completed;
    // Content-Type sent with the POST body. Defaults to the WBXML type every EAS
    // command uses; SendMailCommand's protocol-12.x path overrides it to send the
    // raw MIME message as the body (see EasNetworkCommand::SendRequest overload).
    std::string     m_contentType;
};

/**
 * EasNetworkCommand - Base class for commands that make network requests
 */
class EasNetworkCommand : public EasCommand
{
public:
    EasNetworkCommand(EasClient& client, EasCommandType::Type type, Priority priority = NormalPriority);
    virtual ~EasNetworkCommand();

    virtual void Run();

    // Cancel() also stops the transfer that is on its way, if there is one: see
    // AbortTransfer().
    virtual void Cancel();

    // Stop the transfer this command has on a worker thread. The worker sees
    // the request the next time libcurl calls its progress function (about once
    // a second while nothing moves, more often otherwise) and ends the transfer
    // there; the completion then arrives on the main loop as it always does,
    // once, and goes to HandleTransferAborted() instead of the response
    // handlers - also when the answer happened to be complete already. With no
    // transfer on its way this only marks the command; one started afterwards
    // ends at its first progress call. May be called from any thread.
    void AbortTransfer();
    bool IsTransferAborted() const { return m_abortTransfer.load(); }

    // How long libcurl may take over one transfer of this command, in seconds.
    // 30 for a request and its answer; a command the server holds open on
    // purpose (Ping) says how long that is.
    virtual long GetTransferTimeoutSeconds() const { return 30; }

    // Drain and tear down the shared HTTP worker pool. Called once from the
    // service shutdown path (EasBusDispatcher::close()) BEFORE the EasClients are
    // destroyed, so no worker is still touching a curl handle / command when the
    // command graph goes away. Safe to call when the pool was never created.
    static void ShutdownHttpTransfers();

protected:
    void SendRequest();
    void SendRequest(const std::vector<unsigned char>& wbxml);
    // Send an arbitrary request body with an explicit Content-Type. Used by
    // SendMailCommand to POST a raw RFC822 MIME message (protocol < 14.0) instead
    // of a WBXML document. The WBXML SendRequest above delegates here with the
    // standard application/vnd.ms-sync.wbxml type.
    // Virtual because it is the one place a POST leaves for the network: the
    // unit tests override it to capture the request and answer it themselves
    // through HandleHttpResponse() / HandleHttpError(). (OPTIONS goes out
    // through SendOptionsRequest() and OptionsCommand's own handle.)
    virtual void SendRequest(const std::vector<unsigned char>& body, const std::string& contentType);
    void SendOptionsRequest();

    // Hand a fully-configured curl handle to the worker pool. `curl` runs
    // curl_easy_perform() OFF the glib main loop so a long-poll Ping no longer
    // starves queued interactive commands; when it finishes, cleanup + result
    // dispatch (OnTransferComplete) happen back on the main thread. Takes
    // ownership of `curl` and `ownedHeaders` (both freed on the main thread after
    // completion). Subclasses that build their own handle (e.g. OptionsCommand)
    // call this instead of curl_easy_perform(). When m_runTransferSync is set the
    // transfer runs inline on the calling (main) thread instead — see FetchCommand,
    // whose caller reads the result synchronously right after Run().
    // Virtual for the unit tests, like SendRequest() above: OptionsCommand builds
    // its own handle, and this is where its request would leave for the network.
    virtual void PerformTransferAsync(CURL* curl, struct curl_slist* ownedHeaders);

    // Invoked on the MAIN thread once the worker transfer completes. Default
    // routes a transport error to HandleHttpError() and a completed transfer to
    // HandleHttpResponse(), exactly as the old inline code did. Virtual so a
    // subclass could specialise, though none needs to today.
    virtual void OnTransferComplete(CURLcode result, long httpCode);

    // Invoked on the MAIN thread, in place of the response handlers, when the
    // transfer was stopped with AbortTransfer(). Whatever the server sent is
    // not looked at. The default fails the command (which completes it and, for
    // the commands that hold a caller's message, answers that caller).
    virtual void HandleTransferAborted();

    virtual void HandleHttpResponse(int statusCode,
                                    const std::vector<unsigned char>& body);
    void HandleHttpError(int errorCode, const std::string& message);

    // Response storage (accessible by subclasses)
    std::vector<unsigned char>  m_responseBody;
    std::vector<std::string>    m_responseHeaders;

    // When true, PerformTransferAsync() runs the transfer inline on the main
    // thread (legacy synchronous behaviour) instead of on a worker. Only
    // FetchCommand sets this, because the downloadAttachment flow calls Run() and
    // reads Succeeded()/GetData() on the very next line. Default false.
    bool                        m_runTransferSync;

private:
    // CURL callback
    static size_t WriteCallback(void* contents, size_t size, size_t nmemb, void* userp);
    static size_t HeaderCallback(char* buffer, size_t size, size_t nitems, void* userp);
    // WORKER THREAD: non-zero, which ends the transfer, once AbortTransfer() was called.
    static int ProgressCallback(void* userp, curl_off_t dltotal, curl_off_t dlnow,
                                curl_off_t ultotal, curl_off_t ulnow);

    // Set by AbortTransfer() (any thread), read by the worker in
    // ProgressCallback() and by the main thread in OnTransferComplete().
    std::atomic<bool>   m_abortTransfer;

    // Worker-pool plumbing (defined in EasCommand.cpp). Transfer is the per-request
    // state carried main-thread -> worker -> main-thread; the two statics are the
    // GThreadPool worker entry point and the g_idle completion, both C-callable.
    struct Transfer;
    static void     TransferWorker(gpointer data, gpointer userData);
    static gboolean TransferComplete(gpointer data);
    static GThreadPool* s_httpPool;
};

#endif /* EASCOMMAND_H_ */

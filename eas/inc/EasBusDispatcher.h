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

#ifndef EASBUSDISPATCHER_H_
#define EASBUSDISPATCHER_H_

#include "core/MojCoreDefs.h"
#include "core/MojService.h"
#include "core/MojServiceMessage.h"
#include "core/MojServiceRequest.h"
#include "core/MojLog.h"
#include "luna/MojLunaService.h"
#include "client/BusClient.h"
#include "CommonErrors.h"
#include <boost/shared_ptr.hpp>
#include <glib.h>
#include <map>
#include <string>
#include <vector>

class EasClient;
class EasConfig;
class DatabaseInterface;

/**
 * EasBusDispatcher - Luna service bus handler for EAS
 *
 * Handles Luna bus messages and dispatches to appropriate EasClient instances.
 * Each account gets its own EasClient.
 */
class EasBusDispatcher : public MojService::CategoryHandler
{
public:
    // Listener interfaces (matching binary symbols)
    class AutoDiscoverListener {
    public:
        virtual ~AutoDiscoverListener() {}
        virtual void AutoDiscoverSuccess(const std::string& serverUrl) = 0;
        virtual void AutoDiscoverFailure(MailError::ErrorCode error) = 0;
    };

    class ValidationListener {
    public:
        virtual ~ValidationListener() {}
        virtual void ValidationSuccess() = 0;
        virtual void ValidationFailure(MailError::ErrorCode error) = 0;
    };

    EasBusDispatcher(MojLunaService& service,
                     boost::shared_ptr<DatabaseInterface> dbInterface);
    virtual ~EasBusDispatcher();

    // MojService::CategoryHandler methods
    virtual MojErr open();
    virtual MojErr close();

    // Client management
    MojRefCountedPtr<EasClient> GetOrCreateClient(const MojObject& accountId);
    // Take an account's client out of service and out of the map; the next
    // request for the account makes a new one. The client is shut down
    // (EasClient::Shutdown()), but its commands that are running refer to it
    // until they have come back, so it is kept here until then. The client
    // says when (ClientDrained()), and it is let go from the main loop.
    void RemoveClient(const MojObject& accountId);
    void ClientDrained(EasClient* client);

    // Service access
    MojLunaService& GetService() { return m_service; }
    const boost::shared_ptr<DatabaseInterface>& GetDatabaseInterface() const { return m_dbInterface; }

protected:
    static MojLogger s_log;

    // What GetOrCreateClient() makes for an account it has no client for yet,
    // and the directory downloadAttachment writes under. Virtual so that the
    // unit tests can hand out a client that talks to no server, and write
    // where the build user may.
    virtual MojRefCountedPtr<EasClient> CreateClient(const MojObject& accountId);
    virtual std::string AttachmentRoot() const;

    // Luna bus method handlers
    MojErr AccountCreated(MojServiceMessage* msg, MojObject& payload);
    MojErr AccountDeleted(MojServiceMessage* msg, MojObject& payload);
    MojErr AccountUpdated(MojServiceMessage* msg, MojObject& payload);
    MojErr AccountEnabled(MojServiceMessage* msg, MojObject& payload);
    MojErr SyncAccount(MojServiceMessage* msg, MojObject& payload);
    MojErr AccountPreferencesChanged(MojServiceMessage* msg, MojObject& payload);
    MojErr SyncFolder(MojServiceMessage* msg, MojObject& payload);
    MojErr ValidateAccount(MojServiceMessage* msg, MojObject& payload);
    MojErr AutoDiscover(MojServiceMessage* msg, MojObject& payload);
    // OAuth2 (Microsoft identity platform, PKCE) — generic cloud-auth customUI
    // contract: getAuthorizeUrl returns {url, codeVerifier}; exchangeCode takes
    // {code, codeVerifier} and returns {credentials:{common:{accessToken,...}}}.
    MojErr GetAuthorizeUrl(MojServiceMessage* msg, MojObject& payload);
    MojErr ExchangeCode(MojServiceMessage* msg, MojObject& payload);
    MojErr DownloadAttachment(MojServiceMessage* msg, MojObject& payload);
    MojErr MoveEmail(MojServiceMessage* msg, MojObject& payload);
    MojErr DeleteEmail(MojServiceMessage* msg, MojObject& payload);
    MojErr SendMail(MojServiceMessage* msg, MojObject& payload);
    MojErr MeetingResponse(MojServiceMessage* msg, MojObject& payload);
    MojErr SearchGal(MojServiceMessage* msg, MojObject& payload);
    MojErr Ping(MojServiceMessage* msg, MojObject& payload);
    MojErr Status(MojServiceMessage* msg, MojObject& payload);

    // Bridge helper: register an Exchange account from a Waydroid-managed OAuth
    // token. The template's createAccount is restricted to com.palm.app.email, so
    // the token bridge can't call it directly; it calls this instead and
    // mojomail-eas (which the template DOES trust) performs createAccount for it.
    MojErr CreateBridgeAccount(MojServiceMessage* msg, MojObject& payload);
    MojErr CreateAccountResponse(MojObject& response, MojErr errCode);

    // Declare Luna method table
    static const MojChar* const ServiceName;
    static const Method s_methods[];

    MojLunaService&                             m_service;
    boost::shared_ptr<DatabaseInterface>        m_dbInterface;
    std::map<MojObject, MojRefCountedPtr<EasClient>> m_clients;
    // Clients RemoveClient() took out of m_clients while commands of theirs
    // were running, and the idle source that lets go of the ones that are done.
    std::vector<MojRefCountedPtr<EasClient> >        m_retiredClients;
    guint                                            m_reapSource;
    void ReapRetiredClients();
    // Shut every client down and tell it this dispatcher is going.
    void ReleaseClients();
    static gboolean ReapCallback(gpointer data);
    MojLogger&                                  m_log;

    // In-flight createBridgeAccount → com.palm.service.accounts/createAccount call.
    // The bridge-supplied credentials are stashed so CreateAccountResponse can
    // start the sync directly with the account _id the Accounts service assigns.
    // The Accounts service's onCreate callback (accountCreated) is blocked for
    // com.palm.eas by LS2 ACGs until a future hub restart picks up the grant, so
    // we cannot rely on it to kick off the first sync.
    MojRefCountedPtr<MojServiceMessage>              m_pendingCreateMsg;
    std::string                                     m_pendingServer;
    std::string                                     m_pendingUsername;
    std::string                                     m_pendingToken;
    MojServiceRequest::ReplySignal::Slot<EasBusDispatcher>  m_createAccountSlot;
};

#endif /* EASBUSDISPATCHER_H_ */

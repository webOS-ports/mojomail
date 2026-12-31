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

#ifndef EASCLIENT_H_
#define EASCLIENT_H_

#include "core/MojObject.h"
#include "core/MojServiceMessage.h"
#include "luna/MojLunaService.h"
#include "client/BusClient.h"
#include "client/CommandManager.h"
#include "db/MojDbClient.h"
#include "EasCoreDefs.h"
#include "data/EasAccount.h"
#include "data/EasFolder.h"
#include "CommonErrors.h"
#include <boost/shared_ptr.hpp>
#include <glib.h>
#include <string>
#include <vector>

class EasBusDispatcher;
class EasCommand;
class EasConfig;
class DatabaseInterface;
class PingCommand;
class PowerManager;
class SyncCommand;

/**
 * EasClient - Main client class for Exchange ActiveSync
 *
 * Manages connection to Exchange server and coordinates sync operations.
 * Based on ImapClient architecture from mojomail-imap.
 */
// Also derives MojSignalHandler (via neither BusClient nor Command::Listener,
// which are plain, non-signal-handler bases) — required because EasClient owns
// MojDbClient::Signal::Slot<EasClient> members (m_getAccountSlot etc.): the slot
// template's handler() accessor needs a MojSignalHandler* to give back to
// MojSignal's internal bookkeeping.
class EasClient : public BusClient, public Command::Listener, public MojSignalHandler
{
public:
    // Client states (matching binary symbols)
    enum State {
        State_None,
        State_NeedsAccountInfo,
        State_GettingAccount,
        State_NeedsOptions,
        State_GettingOptions,
        State_NeedsProvision,
        State_Provisioning,
        State_NeedsFolderSync,
        State_FolderSyncing,
        State_Idle,
        State_Syncing,
        State_Pinging,
        State_Error,
        State_Disabled,
        State_Shutdown
    };

    EasClient(MojLunaService* service,
              EasBusDispatcher* dispatcher,
              const MojObject& accountId,
              const boost::shared_ptr<DatabaseInterface>& dbInterface);
    virtual ~EasClient();

    // Account management
    void SetAccount(const boost::shared_ptr<EasAccount>& account);
    // Seed (or refresh) an account from a fully-populated object (server + token).
    // Looks up any existing db record for this accountId first: on a first login it
    // runs the full OPTIONS/Provision/FolderSync handshake, on a repeat
    // (accountCreated again, or an accountUpdated token refresh) it overlays the new
    // token onto the existing record and resumes sync without re-provisioning or
    // creating a duplicate row. Used by accountCreated/accountUpdated.
    void SeedAccount(const boost::shared_ptr<EasAccount>& account);
    // Like SeedAccount, but the bearer token is not in hand: the account carries
    // server/username/deviceId, and the OAuth access token lives in the Accounts
    // service keystore. Fetch it via com.palm.service.accounts/readCredentials,
    // then seed the state machine. Used by the standard accounts-framework
    // onCreate path (which passes only {accountId, config}, never the token).
    void SeedAccountWithCredentials(const boost::shared_ptr<EasAccount>& account);
    const boost::shared_ptr<EasAccount>& GetAccount() const { return m_account; }
    const MojObject& GetAccountId() const { return m_accountId; }
    std::string GetAccountIdString() const { return m_accountIdString; }
    bool HasAccount() const;

    // Cache of the account's single EAS calendar _id, shared across every Calendar
    // SyncCommand (there is one per window). The first command resolves it (find or
    // create) and caches it here; the rest reuse it, so a multi-window Calendar
    // prime does not race to create duplicate "Exchange" calendar records.
    bool HasCachedCalendarId() const { return m_calendarIdKnown; }
    const MojObject& CachedCalendarId() const { return m_calendarId; }
    void SetCachedCalendarId(const MojObject& id) { m_calendarId = id; m_calendarIdKnown = true; }

    // State management
    State GetState() const { return m_state; }
    void SetState(State state);
    bool IsShutdown() const { return m_state == State_Shutdown; }
    // Shut down or disabled: nothing is started, and nothing that comes back
    // moves the state.
    bool IsStopped() const { return m_state == State_Shutdown || m_state == State_Disabled; }

    // Take the client out of service for good: the account was deleted, or
    // the service is closing. Push stops, the commands that wait are failed,
    // the transfers of those that run are stopped, and the lookups the client
    // has out are dropped. The commands that run still end by themselves, and
    // each refers to this client: whoever lets go of it must keep it until
    // HasActiveCommands() is false (EasBusDispatcher::RemoveClient() does).
    // A purge that is under way (PurgeAccountData()) carries on.
    void Shutdown();
    bool HasActiveCommands() const;
    // The dispatcher is going away (the service is closing). A client can
    // outlive it by a moment: a transfer that has finished holds its client
    // until the main loop has delivered it.
    void DetachDispatcher() { m_busDispatcher = NULL; }

    // accountEnabled. Disable() stops the client the way Shutdown() does, but
    // it can be taken into service again: Enable() does, and syncs the account
    // (which starts push for an account in push mode). Enable() on a client
    // that is not disabled syncs the account if the client is doing nothing,
    // and otherwise leaves it to what it is doing. A seed that arrives while
    // the client is disabled (a refreshed token) is kept and used by Enable().
    void Disable();
    void Enable();
    const char* GetStateName(State state);

    // Command management
    void QueueCommand(MojRefCountedPtr<class EasCommand> command);
    void CheckQueue();

    // Command::Listener interface
    virtual void CommandComplete(Command* command);

    // Sync operations
    void SyncAccount();
    // reset: forget the folder's sync key first, so everything in the sync
    // window is downloaded again.
    void SyncFolder(const MojObject& folderId, bool reset = false);
    void StartPing();
    void StopPing();

    // How often the account syncs is the user's choice, kept in the account
    // record as syncFrequencyMins (see EasAccount): push, every so many
    // minutes, or only when asked. For an interval the activity manager is
    // given an activity that calls syncAccount on it, and another one watches
    // the record's settings (the kind's EasConfigRev) and calls
    // accountPreferencesChanged when the email app's Account Settings write
    // them. Both are kept in step with the account whenever one is set
    // (SetAccount()), and are taken away with the account (PurgeAccountData()).
    //
    // The sync the schedule asked for has been started: the activity is given
    // back, to come again after the interval.
    void ScheduledSyncStarted(MojInt64 activityId);
    // The settings in the record changed: read them, and go by them.
    void PreferencesChanged();
    // The interval the activity manager takes for one of that many minutes:
    // its "smart" intervals are the only ones it has, so anything else is
    // rounded up to the next of them, and a day is the longest.
    static const char* ScheduleInterval(int minutes);
    static std::string ScheduledSyncName(const std::string& accountId);
    static std::string PreferencesWatchName(const std::string& accountId);

    // Account teardown (accountDeleted): delete this account's db8 data — mail,
    // folders and the account record. mojomail-eas owns those kinds, so the
    // Accounts service's own del is permission-denied and the purge must run here.
    void PurgeAccountData();

    // Repopulate the in-memory folder working set from db8 (cold client after a
    // restart), then run the syncs that waited for it (RunDeferredSyncs()). See
    // m_syncAfterFolderSync / the cold-client path.
    void LoadFoldersFromDatabase();

    // Folder working-set lookups (populated by FolderSync; see m_folders). Used by
    // the mail-action commands to turn a folder db8 _id (or EAS server id) handed
    // over the bus into the EAS collection id the protocol needs.
    // folderId may be either the db8 _id or the EAS serverId. Returns false if the
    // folder is not in the in-memory working set.
    bool GetFolderServerId(const MojObject& folderId, std::string& serverIdOut) const;
    // Map an EAS collection (server) id back to the folder's db8 _id.
    bool GetFolderIdByServerId(const std::string& serverId, MojObject& folderIdOut) const;
    // Current per-folder Sync key (by EAS server id), or "" if unknown.
    std::string GetFolderSyncKeyByServerId(const std::string& serverId) const;
    // Update the in-memory per-folder Sync key after a standalone Sync (e.g. the
    // delete-via-Sync in DeleteEmailCommand). Not persisted: on a cold restart the
    // stale key simply triggers a Status-3 resync of that folder, which self-heals.
    void UpdateFolderSyncKey(const std::string& serverId, const std::string& newSyncKey);

    // Protocol info
    std::string GetProtocolVersion() const { return m_protocolVersion; }
    void SetProtocolVersion(const std::string& version) { m_protocolVersion = version; }
    std::string GetPolicyKey() const { return m_policyKey; }
    void SetPolicyKey(const std::string& key) { m_policyKey = key; }

    // Service access
    EasBusDispatcher* GetBusDispatcher() const { return m_busDispatcher; }
    const boost::shared_ptr<DatabaseInterface>& GetDatabaseInterface() const { return m_dbInterface; }
    MojLogger& GetLogger() { return m_log; }

    // Error handling
    void SetAccountError(MailError::ErrorCode errorCode, const std::string& errorText);
    void ClearAccountError();

    // Command callbacks
    void OptionsSuccess(float version, const std::string& serverType, bool searchSupported);
    void ProvisionSuccess(const std::string& policyKey);
    void FolderSyncSuccess(const std::string& syncKey,
                           const std::vector<class EasFolder>& folders);
    void FolderSyncRequired();
    // The server refused the folder list's sync key: forget it, so that the
    // FolderSync that follows asks for the whole list again.
    void FolderSyncKeyInvalid();
    void SyncComplete(const std::string& folderId,
                      const std::string& newSyncKey,
                      const std::vector<MojObject>& adds,
                      const std::vector<MojObject>& changes,
                      const std::vector<std::string>& deletes,
                      bool moreAvailable);
    void SyncKeyInvalid(const std::string& folderId);
    // The results of a Ping. One that is not waited for any more (StopPing(),
    // or another command cancelled the ping) changes nothing.
    void PingNoChanges();
    void PingChangesDetected(const std::vector<std::string>& folderIds);
    void PingFailed(MailError::ErrorCode error, const std::string& text);
    // The server named the heartbeat interval it accepts (Ping status 5).
    void PingHeartbeatChanged(int seconds);

protected:
    // State-machine transitions (constructs + queues the relevant EasCommand).
    void GetAccountFromDatabase();
    void RunOptionsCommand();
    void RunProvisionCommand();
    void RunFolderSyncCommand();
    void QueueSyncCommands();
    // What Shutdown() and Disable() share.
    void Halt(State state);
    // Run what SyncAccount()/SyncFolder() were asked for before the client was
    // ready (m_syncAfterFolderSync, m_foldersToSync). Called once it is idle
    // with its folders in memory.
    void RunDeferredSyncs();
    void QueuePingCommand();
    void CancelPingCommand();
    // Queue a Sync of m_folders[index].
    void QueueFolderSync(size_t index);

    // Push. StartPing() says push is wanted (m_pushWanted) and sends a Ping when
    // nothing else is on its way; from then on the client keeps one out whenever
    // it is idle with an empty queue, until StopPing(). A Ping is alone on the
    // wire: any other command that is queued cancels it (InterruptPing()), and
    // CommandComplete() sends the next one when the queue has drained.
    //
    // A Ping that fails, or that the server answers at once again and again,
    // is not followed by the next one directly but after a wait that doubles
    // (SchedulePingRetry()), so a server that refuses can never be asked in a
    // loop. After kPingMaxFailures refusals in a row push stops and the account
    // record gets the error; a connection that fails is tried again for as
    // long as push is wanted, at the longest wait.
    void InterruptPing();
    // What every answered Ping does first; false when it is not waited for.
    bool TakePingResult();
    void SendPing();
    void SchedulePingRetry();
    void PingRetryDue();
    static gboolean PingRetryCallback(gpointer data);
    void DisarmPingRetry();
    // Virtual for the unit tests, which have no minutes to wait and no clock
    // to watch: the timer that calls PingRetryDue(), the wait it starts from,
    // and the time a Ping's answer is measured with.
    virtual void ArmPingRetry(int seconds);
    virtual int PingRetryBaseSeconds() const { return 30; }
    virtual gint64 MonotonicSeconds() const;

    // Where the state machine makes its commands, one virtual for each kind. The
    // unit tests override these to hand back commands whose requests stay in the
    // test instead of going to curl; nothing else does.
    virtual MojRefCountedPtr<EasCommand> CreateOptionsCommand();
    virtual MojRefCountedPtr<EasCommand> CreateProvisionCommand();
    virtual MojRefCountedPtr<EasCommand> CreateFolderSyncCommand();
    virtual MojRefCountedPtr<SyncCommand> CreateSyncCommand(const MojObject& folderId);
    virtual MojRefCountedPtr<PingCommand> CreatePingCommand();

    // db8 persistence (fire-and-forget from the caller's perspective — a command
    // completes on the EAS protocol round trip, not on the local db8 write; see
    // the *Response handlers below, which just log outcome).
    void SaveAccountToDatabase();

    // db8 response handlers (MojDbClient::Signal::Slot targets)
    MojErr GetAccountResponse(MojObject& response, MojErr errCode);
    MojErr SaveAccountResponse(MojObject& response, MojErr errCode);

    // com.palm.service.accounts/readCredentials response (for SeedAccountWithCredentials)
    MojErr ReadCredentialsResponse(MojObject& response, MojErr errCode);

    // PIM capability self-heal: ensure the account advertises the CALENDAR,
    // CONTACTS and REMOTECONTACTS capability providers. The Calendar and Contacts
    // apps only surface an account's calendars/contacts when its capabilityProviders
    // list the matching capability, and enyo's GalService likewise needs
    // REMOTECONTACTS for GAL in Compose. Accounts created before the template gained
    // these providers lack them; this reads the account (getAccountInfo) and adds
    // whichever are missing via modifyAccount. Idempotent, fire-and-forget, and
    // independent of the sync state machine. mojomail-eas is in the template's
    // write/read permissions, so the Accounts service accepts the call.
    void EnsurePimCapabilities();
    MojErr GetAccountInfoResponse(MojObject& response, MojErr errCode);
    MojErr ModifyCapabilitiesResponse(MojObject& response, MojErr errCode);

    // Tell the activity manager what the account's settings ask for: the
    // scheduled sync (made, replaced or cancelled) and the watch on the
    // settings. Nothing is sent for what it was told already.
    void UpdateSyncSchedule();
    void UpdatePreferencesWatch();
    void CancelActivity(MojServiceRequest::ReplySignal::SlotRef slot, const std::string& name);
    MojErr ScheduleResponse(MojObject& response, MojErr errCode);
    MojErr PreferencesWatchResponse(MojObject& response, MojErr errCode);
    // The answer to a request to the activity manager that nothing waits for.
    MojErr ActivityResponse(MojObject& response, MojErr errCode);
    // The record, read again for PreferencesChanged().
    MojErr PreferencesResponse(MojObject& response, MojErr errCode);

    // Shared response handler for PurgeAccountData()'s deletes (logs the deleted
    // count / any error; the teardown is otherwise fire-and-forget).
    MojErr PurgeResponse(MojObject& response, MojErr errCode);

    // Response for PurgeAccountData()'s folder lookup: collects the account's
    // folder ids, deletes their mail (email.eas is indexed by folderId, not
    // accountId), then deletes the folders and the account record.
    MojErr PurgeFoldersResponse(MojObject& response, MojErr errCode);

    // Response for LoadFoldersFromDatabase(): rebuild m_folders, then run what
    // waited for them.
    MojErr LoadFoldersResponse(MojObject& response, MojErr errCode);

    static MojLogger s_log;

    EasBusDispatcher*                       m_busDispatcher;
    boost::shared_ptr<DatabaseInterface>    m_dbInterface;
    boost::shared_ptr<EasAccount>           m_account;
    // Account handed to SeedAccount() while its GetAccountFromDatabase() lookup is
    // in flight. It carries the fresh server/token; GetAccountResponse() merges it
    // with any existing db record (keeping that record's _id/_rev + provisioning)
    // so a re-seed or token refresh updates the one row in place instead of
    // creating a duplicate. Cleared as soon as GetAccountResponse() consumes it.
    boost::shared_ptr<EasAccount>           m_seedAccount;
    // Account handed to SeedAccountWithCredentials() while its readCredentials
    // request is out. It has no token yet, so it is kept apart from m_account:
    // as m_account it replaced the account the client was working with, and a
    // SetAccountError() in between saved it, tokenless, as the account record.
    boost::shared_ptr<EasAccount>           m_credentialsAccount;
    boost::shared_ptr<CommandManager>       m_commandManager;
    boost::shared_ptr<PowerManager>         m_powerManager;

    MojObject       m_accountId;
    std::string     m_accountIdString;
    MojObject       m_calendarId;           // account's EAS calendar _id (see HasCachedCalendarId)
    bool            m_calendarIdKnown = false;
    MojLogger&      m_log;
    State           m_state;

    // Protocol state
    std::string     m_protocolVersion;
    std::string     m_policyKey;
    std::string     m_folderSyncKey;

    // Folders known for this account (populated from FolderSyncSuccess). Used to
    // fan SyncAccount() out into one SyncCommand per folder. NOTE: FolderSyncSuccess
    // currently only reports ADDS (see EasClient.cpp), so this is accurate for the
    // first FolderSync of a new account but does not yet track later updates/
    // deletes across repeat FolderSyncs — a follow-up gap, not a blocker for
    // getting a first sync working.
    std::vector<EasFolder>  m_folders;

    // Ping state. m_pingActive: a Ping is queued or on the wire and its answer
    // is waited for; m_pingCommand is that Ping.
    bool            m_pingActive;
    int             m_pingHeartbeat;
    MojRefCountedPtr<PingCommand>   m_pingCommand;
    bool            m_pushWanted;           // StartPing() asked for push, StopPing() has not ended it
    gint64          m_pingStartedAt;        // MonotonicSeconds() when the Ping was queued
    int             m_pingFailures;         // failed Pings in a row
    int             m_pingQuickReturns;     // Pings in a row answered within kPingQuickSeconds
    bool            m_pingRetryPending;     // the next Ping waits for PingRetryDue()
    guint           m_pingRetryTimer;       // glib source of that wait, 0 when none
    bool            m_pushErrorReported;    // the account record carries the error of a failed push

    // Set when a seed/refresh needs a sync (and, in push mode, DirectPush) to run
    // once the account's folder list is in hand. FolderSyncSuccess() checks it and
    // calls SyncAccount() instead of just going idle, so a freshly created account
    // — or a cold client after a restart, whose in-memory m_folders is empty until
    // a FolderSync repopulates it — actually pulls mail without waiting for an
    // external syncAccount call. SyncAccount() sets it too when it is called
    // before the client is ready (see there), so that request is not lost.
    bool            m_syncAfterFolderSync;

    // The same for SyncFolder(): the folders (as the caller named them, db8 _id
    // or server id) it was asked to sync before the client had its folders, and
    // whether each is to start over. Run by RunDeferredSyncs().
    struct DeferredFolderSync {
        MojObject   folderId;
        bool        reset;
    };
    std::vector<DeferredFolderSync> m_foldersToSync;

    // Whether m_folders has been filled, from db8 or by a FolderSync, since this
    // client was made. Until then an empty m_folders means "not read yet", not
    // "the account has no folders".
    bool            m_foldersLoaded;

    // Account-save serialization. OptionsSuccess/ProvisionSuccess/FolderSyncSuccess
    // can each call SaveAccountToDatabase() before the first save's response has
    // captured the assigned _id; without this guard every such put has no _id and
    // db8 creates a NEW record (duplicate account rows). m_saveInFlight blocks a
    // second concurrent put and m_saveAgain coalesces the pending requests into one
    // follow-up save (which carries the _id and updates in place). The coalesced
    // follow-up is issued from inside SaveAccountResponse (the save slot's own
    // fire callback); a MojSignal slot cannot be re-armed while it is still
    // connected to the firing request, so two slots are used alternately
    // (m_saveSlot2 toggles) — the follow-up always goes out on the slot that is
    // not currently dispatching.
    bool            m_saveInFlight;
    bool            m_saveAgain;
    bool            m_saveSlot2;

    MojDbClient::Signal::Slot<EasClient>    m_getAccountSlot;
    MojDbClient::Signal::Slot<EasClient>    m_saveAccountSlot;
    MojDbClient::Signal::Slot<EasClient>    m_saveAccountSlot2;
    MojServiceRequest::ReplySignal::Slot<EasClient>  m_readCredsSlot;
    // GAL self-heal (EnsureRemoteContactsCapability): getAccountInfo + modifyAccount.
    MojServiceRequest::ReplySignal::Slot<EasClient>  m_getAccountInfoSlot;
    MojServiceRequest::ReplySignal::Slot<EasClient>  m_modifyCapsSlot;

    // One slot per kind purged by PurgeAccountData() (mail, folders, account).
    MojDbClient::Signal::Slot<EasClient>    m_delEmailsSlot;
    MojDbClient::Signal::Slot<EasClient>    m_delFoldersSlot;
    MojDbClient::Signal::Slot<EasClient>    m_delAccountSlot;

    MojDbClient::Signal::Slot<EasClient>    m_loadFoldersSlot;
    MojDbClient::Signal::Slot<EasClient>    m_purgeFoldersSlot;

    // What the activity manager was last told. m_scheduledSyncMins: the
    // interval of the scheduled sync, 0 for none, kScheduleUnknown before the
    // first time and after a request that failed. m_watchedConfigRev: the
    // EasConfigRev the preferences watch waits to be passed, kWatchUnknown
    // likewise.
    enum { kScheduleUnknown = -1 };
    enum { kWatchUnknown = -1 };
    int             m_scheduledSyncMins;
    MojInt64        m_watchedConfigRev;

    MojServiceRequest::ReplySignal::Slot<EasClient>  m_scheduleSlot;
    MojServiceRequest::ReplySignal::Slot<EasClient>  m_cancelScheduleSlot;
    MojServiceRequest::ReplySignal::Slot<EasClient>  m_prefsWatchSlot;
    MojServiceRequest::ReplySignal::Slot<EasClient>  m_cancelPrefsWatchSlot;
    MojServiceRequest::ReplySignal::Slot<EasClient>  m_completeActivitySlot;
    MojDbClient::Signal::Slot<EasClient>    m_preferencesSlot;
};

#endif /* EASCLIENT_H_ */

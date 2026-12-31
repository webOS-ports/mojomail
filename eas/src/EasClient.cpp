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

#include "EasClient.h"
#include "EasBusDispatcher.h"
#include "data/EasAccount.h"
#include "data/EasFolder.h"
#include "data/DatabaseInterface.h"
#include "commands/EasCommand.h"
#include "commands/OptionsCommand.h"
#include "commands/ProvisionCommand.h"
#include "commands/FolderSyncCommand.h"
#include "commands/SyncCommand.h"
#include "commands/PingCommand.h"
#include "activity/ActivityBuilder.h"
#include "CommonMacros.h"
#include "db/MojDbQuery.h"

#include <algorithm>
#include <string>

using namespace boost;
using namespace std;

MojLogger EasClient::s_log("com.palm.eas.client");

namespace {

// A Ping is held by the server until something changes or the heartbeat runs
// out. One that is answered sooner than this did not wait for anything.
const gint64 kPingQuickSeconds = 5;
// That many such answers in a row, and the next Ping waits.
const int kPingQuickLimit = 3;
// Pings the server refused, in a row, before push is given up.
const int kPingMaxFailures = 5;
// The wait before the next Ping doubles at most this often: 30 s to 8 min.
const int kPingMaxBackoffSteps = 4;

// obj[key] when it is a string that is not empty. MojObject's own string
// getter turns a value of any type into text - null into "null", an object
// into its JSON - and that must not pass for a token or an id in a reply.
bool GetNonEmptyString(const MojObject& obj, const MojChar* key, std::string& out)
{
    MojObject value;
    if (!obj.get(key, value) || value.type() != MojObject::TypeString) {
        return false;
    }
    MojString str;
    if (value.stringValue(str) != MojErrNone || str.length() == 0) {
        return false;
    }
    out = str.data();
    return true;
}

} // namespace

// State names for logging (matches binary's stateNames array)
static const char* s_stateNames[] = {
    "None",
    "NeedsAccountInfo",
    "GettingAccount",
    "NeedsOptions",
    "GettingOptions",
    "NeedsProvision",
    "Provisioning",
    "NeedsFolderSync",
    "FolderSyncing",
    "Idle",
    "Syncing",
    "Pinging",
    "Error",
    "Disabled",
    "Shutdown"
};

EasClient::EasClient(MojLunaService* service,
                     EasBusDispatcher* dispatcher,
                     const MojObject& accountId,
                     const boost::shared_ptr<DatabaseInterface>& dbInterface)
    : BusClient(service)
    , m_busDispatcher(dispatcher)
    , m_dbInterface(dbInterface)
    , m_commandManager(new CommandManager(10, true))  // Max 10 concurrent commands
    , m_accountId(accountId)
    , m_log(s_log)
    , m_state(State_NeedsAccountInfo)
    , m_pingActive(false)
    , m_pingHeartbeat(540)  // Default 9 minutes
    , m_pushWanted(false)
    , m_pingStartedAt(0)
    , m_pingFailures(0)
    , m_pingQuickReturns(0)
    , m_pingRetryPending(false)
    , m_pingRetryTimer(0)
    , m_pushErrorReported(false)
    , m_syncAfterFolderSync(false)
    , m_foldersLoaded(false)
    , m_saveInFlight(false)
    , m_saveAgain(false)
    , m_saveSlot2(false)
    , m_getAccountSlot(this, &EasClient::GetAccountResponse)
    , m_saveAccountSlot(this, &EasClient::SaveAccountResponse)
    , m_saveAccountSlot2(this, &EasClient::SaveAccountResponse)
    , m_readCredsSlot(this, &EasClient::ReadCredentialsResponse)
    , m_getAccountInfoSlot(this, &EasClient::GetAccountInfoResponse)
    , m_modifyCapsSlot(this, &EasClient::ModifyCapabilitiesResponse)
    , m_delEmailsSlot(this, &EasClient::PurgeResponse)
    , m_delFoldersSlot(this, &EasClient::PurgeResponse)
    , m_delAccountSlot(this, &EasClient::PurgeResponse)
    , m_loadFoldersSlot(this, &EasClient::LoadFoldersResponse)
    , m_purgeFoldersSlot(this, &EasClient::PurgeFoldersResponse)
    , m_scheduledSyncMins(kScheduleUnknown)
    , m_watchedConfigRev(kWatchUnknown)
    , m_scheduleSlot(this, &EasClient::ScheduleResponse)
    , m_cancelScheduleSlot(this, &EasClient::ActivityResponse)
    , m_prefsWatchSlot(this, &EasClient::PreferencesWatchResponse)
    , m_cancelPrefsWatchSlot(this, &EasClient::ActivityResponse)
    , m_completeActivitySlot(this, &EasClient::ActivityResponse)
    , m_preferencesSlot(this, &EasClient::PreferencesResponse)
{
    // Convert account ID to string for logging
    MojString idStr;
    m_accountId.stringValue(idStr);
    m_accountIdString = idStr.data();

    MojLogInfo(m_log, "EasClient created for account %s", m_accountIdString.c_str());
}

EasClient::~EasClient()
{
    // The timer has this client's address.
    DisarmPingRetry();
    MojLogInfo(m_log, "EasClient destroyed for account %s", m_accountIdString.c_str());
}

const char* EasClient::GetStateName(State state)
{
    if (state >= 0 && state < sizeof(s_stateNames) / sizeof(s_stateNames[0])) {
        return s_stateNames[state];
    }
    return "Unknown";
}

void EasClient::SetState(State state)
{
    if (m_state != state) {
        MojLogInfo(m_log, "EasClient state change: %s -> %s (account %s)",
                   GetStateName(m_state), GetStateName(state), m_accountIdString.c_str());
        m_state = state;
    }
}

void EasClient::SetAccount(const boost::shared_ptr<EasAccount>& account)
{
    MojLogTrace(m_log);

    if (account.get()) {
        m_account = account;

        // Get protocol settings from account
        m_protocolVersion = account->GetProtocolVersion();
        m_policyKey = account->GetPolicyKey();
        m_folderSyncKey = account->GetFolderSyncKey();

        // The command manager starts paused (like imap/pop) so no command runs
        // before the account/token is available. Now that we have the account,
        // resume it so the OPTIONS/Provision/FolderSync/Sync commands dispatch;
        // nothing else ever resumed it, which left the handshake stalled.
        m_commandManager->Resume();

        // What the account's settings ask of the activity manager.
        if (!IsStopped()) {
            UpdateSyncSchedule();
            UpdatePreferencesWatch();
        }

        if (m_state == State_GettingAccount) {
            // Determine next state based on what we have
            if (m_protocolVersion.empty()) {
                SetState(State_NeedsOptions);
            } else if (m_policyKey.empty()) {
                SetState(State_NeedsProvision);
            } else if (m_folderSyncKey.empty() || m_folderSyncKey == "0") {
                SetState(State_NeedsFolderSync);
            } else {
                SetState(State_Idle);
            }
            CheckQueue();
        }
    } else {
        MojLogError(m_log, "Failed to get account %s from database",
                    m_accountIdString.c_str());
        SetState(State_Error);
    }
}

bool EasClient::HasAccount() const
{
    return m_account.get() != NULL;
}

void EasClient::QueueCommand(MojRefCountedPtr<EasCommand> command)
{
    MojLogTrace(m_log);

    if (m_state == State_Shutdown || m_state == State_Disabled) {
        MojLogWarning(m_log, "Cannot queue command - client is %s",
                      GetStateName(m_state));
        // Fail it rather than drop it: a command that answers a bus call (a
        // searchGal) answers it from there, and its caller is not left waiting.
        command->Cancel();
        command->Failure(MailError::CONNECTION_FAILED, "Account is disabled");
        return;
    }

    // A Ping is held open by the server for minutes, and what it watches is
    // about to change under it. Whatever else is to be sent ends it; the next
    // one goes out when the queue has drained (CommandComplete()).
    if (m_pingActive && command.get() != m_pingCommand.get()) {
        InterruptPing();
    }

    m_commandManager->QueueCommand(command, false);
    CheckQueue();
}

void EasClient::CheckQueue()
{
    MojLogTrace(m_log);

    if (m_state == State_Shutdown || m_state == State_Disabled) {
        return;
    }

    // State machine - handle protocol requirements before running commands
    switch (m_state) {
        case State_NeedsAccountInfo:
            // Need to fetch account from database
            SetState(State_GettingAccount);
            GetAccountFromDatabase();
            return;

        case State_GettingAccount:
            // Waiting for account info
            return;

        case State_NeedsOptions:
            // Need to run OPTIONS command
            SetState(State_GettingOptions);
            RunOptionsCommand();
            return;

        case State_GettingOptions:
            // The OPTIONS command is queued; dispatch it and wait for its
            // completion callback (OptionsSuccess) to advance the state. The
            // protocol-handshake states must run commands themselves — only
            // Idle/Syncing/Pinging did, which left the handshake stalled.
            m_commandManager->RunCommands();
            return;

        case State_NeedsProvision:
            // Need to run Provision command
            SetState(State_Provisioning);
            RunProvisionCommand();
            return;

        case State_Provisioning:
            // Waiting for provision response — dispatch the queued command.
            m_commandManager->RunCommands();
            return;

        case State_NeedsFolderSync:
            // Need to run FolderSync command
            SetState(State_FolderSyncing);
            RunFolderSyncCommand();
            return;

        case State_FolderSyncing:
            // Waiting for folder sync response — dispatch the queued command.
            m_commandManager->RunCommands();
            return;

        case State_Idle:
        case State_Syncing:
        case State_Pinging:
            // Can run queued commands
            m_commandManager->RunCommands();
            break;

        case State_Error:
        case State_Disabled:
        case State_Shutdown:
            // Don't run commands
            break;

        default:
            break;
    }
}

void EasClient::CommandComplete(Command* command)
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "Command complete: %s", command->Describe().c_str());

    // Remove from command manager
    m_commandManager->CommandComplete(command);

    if (m_state == State_Shutdown) {
        // Out of service. When the last command has come back nothing refers
        // to this client any more, and the dispatcher that kept it for them
        // can let go (not from here: that command is still on the stack).
        if (m_busDispatcher && m_commandManager->GetActiveCommandCount() == 0) {
            m_busDispatcher->ClientDrained(this);
        }
        return;
    }

    // A step of the handshake moves the state on before it completes
    // (OptionsSuccess() and so on). One that completes with the state where it
    // was has failed. The client used to stay in that state, which only waits:
    // nothing ran the step again until a new seed, so a single unreachable
    // server at the wrong moment stopped the account until the token was next
    // refreshed. Go back to needing the step instead. It is not sent again from
    // here - that would hammer a server that keeps refusing - but by the next
    // request that calls CheckQueue(): a syncAccount, a syncFolder, a command.
    const std::string name = command->Describe();
    if (m_state == State_GettingOptions && name == "Options") {
        SetState(State_NeedsOptions);
        return;
    }
    if (m_state == State_Provisioning && name == "Provision") {
        SetState(State_NeedsProvision);
        return;
    }
    if (m_state == State_FolderSyncing && name == "FolderSync") {
        SetState(State_NeedsFolderSync);
        return;
    }

    // Once every queued sync has finished (state machine ran through
    // QueueSyncCommands()'s whole folder list), go idle and start pushing —
    // nothing else currently observes the queue draining to make this
    // transition (see the State_Syncing case in CheckQueue()).
    const bool drained = m_commandManager->GetPendingCommandCount() == 0 &&
                         m_commandManager->GetActiveCommandCount() == 0;
    if (m_state == State_Syncing && drained) {
        SetState(State_Idle);
        StartPing();
        return;
    }

    // The same when push is on and the last of anything else has finished: a
    // Ping that was answered, one that was cancelled for a command, and that
    // command. StartPing() decides whether the next one goes out now or after
    // a wait.
    if (m_state == State_Idle && drained && m_pushWanted && !m_pingActive) {
        StartPing();
        return;
    }

    // Check for more commands
    CheckQueue();
}

void EasClient::SyncAccount()
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "SyncAccount requested for %s", m_accountIdString.c_str());

    if (m_state == State_Pinging) {
        // Push is waiting on the server; a sync that is asked for goes first.
        // (It used to be ignored in this state.) The Ping starts again when the
        // sync is over.
        InterruptPing();
    }

    if (m_state == State_Idle) {
        if (m_folders.empty() && !m_foldersLoaded && m_dbInterface) {
            // Idle, but the folders were never read: the client was made by
            // another request (a sendMail, a searchGal), which needs none. Read
            // them, then sync; with no folders there is nothing to sync.
            m_syncAfterFolderSync = true;
            LoadFoldersFromDatabase();
            return;
        }
        m_syncAfterFolderSync = false;
        SetState(State_Syncing);
        QueueSyncCommands();
        return;
    }

    switch (m_state) {
        case State_NeedsAccountInfo:
        case State_GettingAccount:
        case State_NeedsOptions:
        case State_GettingOptions:
        case State_NeedsProvision:
        case State_Provisioning:
        case State_NeedsFolderSync:
        case State_FolderSyncing:
            // Not ready yet. After a restart of the service the client of an
            // account is made by the first request for it, and when that is a
            // syncAccount nothing else loads the account: the request used to be
            // dropped here, and so was every one after it, until an
            // accountCreated/accountUpdated seeded the client. Remember it —
            // GetAccountResponse() or FolderSyncSuccess() runs it once the client
            // is idle — and start loading the account if nothing has yet.
            m_syncAfterFolderSync = true;
            CheckQueue();
            break;

        default:
            // Syncing already, in error or shut down: as before, nothing.
            break;
    }
}

void EasClient::SyncFolder(const MojObject& folderId, bool reset)
{
    MojLogTrace(m_log);

    MojString folderIdStr;
    folderId.stringValue(folderIdStr);
    MojLogInfo(m_log, "SyncFolder requested: %s", folderIdStr.data());

    if (IsStopped()) {
        MojLogInfo(m_log, "SyncFolder ignored: client is %s", GetStateName(m_state));
        return;
    }

    // Match either the db8 _id (GetId) or the EAS server id (GetServerId), so a
    // caller can pass whichever it has (e.g. the "serverId" field from a folder
    // query) without first looking up the internal _id.
    std::string folderIdString = folderIdStr.data();
    for (size_t i = 0; i < m_folders.size(); ++i) {
        if (m_folders[i].GetId() == folderId ||
            m_folders[i].GetServerId() == folderIdString) {
            if (reset) {
                // Download the collection again from the start; the items are
                // merged onto the stored rows by serverId.
                m_folders[i].SetSyncKey("0");
            }
            QueueFolderSync(i);
            return;
        }
    }

    // Not there. If that is because the client has no folders yet - it is still
    // loading its account or in the handshake, or was made by a request that
    // needs none - remember the request and get them, as SyncAccount() does.
    // It used to be dropped, so after a restart of the service a syncFolder did
    // nothing until something else had synced the account.
    bool notReady = false;
    switch (m_state) {
        case State_NeedsAccountInfo:
        case State_GettingAccount:
        case State_NeedsOptions:
        case State_GettingOptions:
        case State_NeedsProvision:
        case State_Provisioning:
        case State_NeedsFolderSync:
        case State_FolderSyncing:
            notReady = true;
            break;
        case State_Idle:
            notReady = m_folders.empty() && !m_foldersLoaded && m_dbInterface;
            break;
        default:
            break;
    }
    if (!notReady) {
        MojLogWarning(m_log, "SyncFolder: folder %s not found", folderIdStr.data());
        return;
    }

    bool known = false;
    for (size_t i = 0; i < m_foldersToSync.size(); ++i) {
        if (m_foldersToSync[i].folderId == folderId) {
            m_foldersToSync[i].reset = m_foldersToSync[i].reset || reset;
            known = true;
            break;
        }
    }
    if (!known) {
        DeferredFolderSync deferred;
        deferred.folderId = folderId;
        deferred.reset = reset;
        m_foldersToSync.push_back(deferred);
    }
    MojLogInfo(m_log, "SyncFolder: %s is synced once the account is ready", folderIdStr.data());
    if (m_state == State_Idle) {
        LoadFoldersFromDatabase();
    } else {
        CheckQueue();
    }
}

void EasClient::QueueFolderSync(size_t index)
{
    const EasFolder& folder = m_folders[index];
    MojRefCountedPtr<SyncCommand> cmd = CreateSyncCommand(folder.GetId());
    cmd->SetFolderServerId(folder.GetServerId());
    cmd->SetCollectionClass(folder.GetCollectionClass());
    cmd->SetSyncKey(folder.GetSyncKey());
    if (m_account) {
        cmd->SetFilterType(SyncCommand::FilterTypeForDays(m_account->GetSyncWindow()));
    }
    QueueCommand(cmd);
}

void EasClient::RunDeferredSyncs()
{
    MojLogTrace(m_log);

    std::vector<DeferredFolderSync> folders;
    folders.swap(m_foldersToSync);
    const bool all = m_syncAfterFolderSync;
    m_syncAfterFolderSync = false;

    if (all) {
        // The whole account is synced, which takes these folders with it. Two
        // Syncs of one folder at a time would each make the other's key
        // invalid, so only what "reset" asks for is carried over.
        for (size_t i = 0; i < folders.size(); ++i) {
            if (!folders[i].reset) {
                continue;
            }
            MojString idStr;
            folders[i].folderId.stringValue(idStr);
            for (size_t j = 0; j < m_folders.size(); ++j) {
                if (m_folders[j].GetId() == folders[i].folderId ||
                    m_folders[j].GetServerId() == idStr.data()) {
                    m_folders[j].SetSyncKey("0");
                }
            }
        }
        SyncAccount();
        return;
    }

    for (size_t i = 0; i < folders.size(); ++i) {
        SyncFolder(folders[i].folderId, folders[i].reset);
    }
    if (folders.empty()) {
        CheckQueue();
    }
}

bool EasClient::GetFolderServerId(const MojObject& folderId, std::string& serverIdOut) const
{
    MojString folderIdStr;
    folderId.stringValue(folderIdStr);
    std::string folderIdString = folderIdStr.data();

    for (size_t i = 0; i < m_folders.size(); ++i) {
        if (m_folders[i].GetId() == folderId ||
            m_folders[i].GetServerId() == folderIdString) {
            serverIdOut = m_folders[i].GetServerId();
            return true;
        }
    }
    return false;
}

bool EasClient::GetFolderIdByServerId(const std::string& serverId, MojObject& folderIdOut) const
{
    for (size_t i = 0; i < m_folders.size(); ++i) {
        if (m_folders[i].GetServerId() == serverId) {
            folderIdOut = m_folders[i].GetId();
            return true;
        }
    }
    return false;
}

std::string EasClient::GetFolderSyncKeyByServerId(const std::string& serverId) const
{
    for (size_t i = 0; i < m_folders.size(); ++i) {
        if (m_folders[i].GetServerId() == serverId) {
            return m_folders[i].GetSyncKey();
        }
    }
    return std::string();
}

void EasClient::UpdateFolderSyncKey(const std::string& serverId, const std::string& newSyncKey)
{
    for (size_t i = 0; i < m_folders.size(); ++i) {
        if (m_folders[i].GetServerId() == serverId) {
            m_folders[i].SetSyncKey(newSyncKey);
            MojLogInfo(m_log, "Updated in-memory sync key for folder %s -> %s",
                       serverId.c_str(), newSyncKey.c_str());
            return;
        }
    }
}

void EasClient::StartPing()
{
    MojLogTrace(m_log);

    if (m_pingActive) {
        MojLogDebug(m_log, "Ping already active");
        return;
    }

    if (m_state != State_Idle) {
        MojLogWarning(m_log, "Cannot start ping in state %s", GetStateName(m_state));
        return;
    }

    // Honor the account's sync frequency. DirectPush (a held ping connection that
    // delivers changes in real time) is used only in "push" mode
    // (EasAccount::IsPush()). For a fixed interval or manual sync we must NOT
    // hold a ping open: the scheduled sync activity (UpdateSyncSchedule())
    // calls syncAccount on the interval, a manual account syncs when it is
    // asked to, and the account simply sits idle between syncs.
    if (m_account && !m_account->IsPush()) {
        MojLogInfo(m_log,
                   "Not starting push for %s: sync frequency is %d min (not push)",
                   m_accountIdString.c_str(), m_account->GetSyncFrequency());
        return;
    }

    m_pushWanted = true;

    if (m_pingRetryPending) {
        // The last Ping failed or came back too fast; the next one has its time.
        MojLogInfo(m_log, "Ping for %s waits for its retry", m_accountIdString.c_str());
        return;
    }
    if (m_pingQuickReturns >= kPingQuickLimit) {
        // The server keeps answering at once. Asking again straight away
        // would go round as fast as the network allows.
        SchedulePingRetry();
        return;
    }

    SendPing();
}

void EasClient::SendPing()
{
    MojLogInfo(m_log, "Starting ping for account %s", m_accountIdString.c_str());
    m_pingActive = true;
    SetState(State_Pinging);
    QueuePingCommand();
}

void EasClient::StopPing()
{
    MojLogTrace(m_log);

    // Push is over until the next StartPing(): no Ping after the command that
    // is running, and none when a wait runs out.
    m_pushWanted = false;
    m_pingRetryPending = false;
    DisarmPingRetry();

    if (!m_pingActive) {
        return;
    }

    MojLogInfo(m_log, "Stopping ping for account %s", m_accountIdString.c_str());
    InterruptPing();
}

void EasClient::InterruptPing()
{
    if (!m_pingActive) {
        return;
    }

    // The Ping on the wire is cancelled: its transfer is stopped and the
    // command ends without reporting anything (see PingCommand). Until that has
    // come back through the main loop it still counts as running, but its
    // answer, should one have crossed the cancel, is not waited for.
    m_pingActive = false;
    CancelPingCommand();

    if (m_state == State_Pinging) {
        SetState(State_Idle);
    }
}

bool EasClient::TakePingResult()
{
    if (!m_pingActive || m_state != State_Pinging) {
        MojLogInfo(m_log, "Ping answer for %s is not waited for any more", m_accountIdString.c_str());
        return false;
    }

    m_pingActive = false;
    m_pingCommand.reset();
    SetState(State_Idle);

    m_pingFailures = 0;
    if (MonotonicSeconds() - m_pingStartedAt < kPingQuickSeconds) {
        ++m_pingQuickReturns;
    } else {
        m_pingQuickReturns = 0;
    }

    if (m_pushErrorReported) {
        // Push works again: take back the error PingFailed() put on the account.
        m_pushErrorReported = false;
        ClearAccountError();
    }
    return true;
}

void EasClient::SchedulePingRetry()
{
    int steps = m_pingFailures > 0 ? m_pingFailures - 1 : m_pingQuickReturns - kPingQuickLimit;
    if (steps < 0) {
        steps = 0;
    } else if (steps > kPingMaxBackoffSteps) {
        steps = kPingMaxBackoffSteps;
    }
    const int seconds = PingRetryBaseSeconds() << steps;

    MojLogInfo(m_log, "Next ping for %s in %d s", m_accountIdString.c_str(), seconds);
    m_pingRetryPending = true;
    ArmPingRetry(seconds);
}

void EasClient::ArmPingRetry(int seconds)
{
    DisarmPingRetry();
    m_pingRetryTimer = g_timeout_add_seconds(static_cast<guint>(seconds),
                                             &EasClient::PingRetryCallback, this);
}

void EasClient::DisarmPingRetry()
{
    if (m_pingRetryTimer != 0) {
        g_source_remove(m_pingRetryTimer);
        m_pingRetryTimer = 0;
    }
}

gboolean EasClient::PingRetryCallback(gpointer data)
{
    EasClient* client = static_cast<EasClient*>(data);
    client->m_pingRetryTimer = 0;  // the source goes with this return
    client->PingRetryDue();
    return FALSE;
}

void EasClient::PingRetryDue()
{
    m_pingRetryPending = false;

    // Not idle: something else is running, and the Ping follows it through
    // CommandComplete() and StartPing().
    if (m_pushWanted && !m_pingActive && m_state == State_Idle) {
        SendPing();
    }
}

gint64 EasClient::MonotonicSeconds() const
{
    return g_get_monotonic_time() / G_USEC_PER_SEC;
}

void EasClient::Halt(State state)
{
    StopPing();
    SetState(state);

    m_syncAfterFolderSync = false;
    m_foldersToSync.clear();
    m_credentialsAccount.reset();

    // The lookups whose answers would set the client going again. A purge
    // and a save that are out are left to finish.
    m_getAccountSlot.cancel();
    m_readCredsSlot.cancel();
    m_getAccountInfoSlot.cancel();
    m_modifyCapsSlot.cancel();
    m_loadFoldersSlot.cancel();
    m_preferencesSlot.cancel();
    // What was asked of the activity manager is asked; its answers are only
    // noted, and a request that is waited for keeps this client.
    m_scheduleSlot.cancel();
    m_cancelScheduleSlot.cancel();
    m_prefsWatchSlot.cancel();
    m_cancelPrefsWatchSlot.cancel();
    m_completeActivitySlot.cancel();

    // The commands that wait their turn never get it: fail them, which
    // answers the bus call of one that has one (a searchGal) and takes them
    // off the queue. Copies, as each failure changes the queue.
    typedef std::vector<CommandManager::CommandPtr> Commands;
    std::pair<CommandManager::CommandConstIterator, CommandManager::CommandConstIterator> range =
        m_commandManager->GetPendingCommandIterators();
    const Commands pending(range.first, range.second);
    for (Commands::const_iterator it = pending.begin(); it != pending.end(); ++it) {
        // Everything QueueCommand() takes is an EasCommand.
        EasCommand* command = static_cast<EasCommand*>(it->get());
        command->Cancel();
        command->Failure(MailError::CONNECTION_FAILED, "Request cancelled");
    }

    // The ones that run are told to stop. A transfer ends within about a
    // second and its command fails as cancelled; a command that is past its
    // transfer finishes what it is doing.
    range = m_commandManager->GetActiveCommandIterators();
    const Commands active(range.first, range.second);
    for (Commands::const_iterator it = active.begin(); it != active.end(); ++it) {
        (*it)->Cancel();
    }
}

void EasClient::Shutdown()
{
    MojLogTrace(m_log);

    if (m_state == State_Shutdown) {
        return;
    }
    MojLogInfo(m_log, "Shutting down client for account %s", m_accountIdString.c_str());
    m_seedAccount.reset();
    Halt(State_Shutdown);
}

bool EasClient::HasActiveCommands() const
{
    return m_commandManager->GetActiveCommandCount() > 0;
}

void EasClient::Disable()
{
    MojLogTrace(m_log);

    if (IsStopped()) {
        return;
    }
    MojLogInfo(m_log, "Account %s disabled: no push, no sync", m_accountIdString.c_str());
    m_seedAccount.reset();
    Halt(State_Disabled);
}

void EasClient::Enable()
{
    MojLogTrace(m_log);

    if (m_state != State_Disabled) {
        // Not disabled. The Accounts service says "enabled" for a new account
        // too, once for each capability and next to the accountCreated that
        // seeds it: a client that is at work, or about to be seeded, is left
        // alone. One that only sits there syncs.
        if (!m_credentialsAccount.get() &&
            (m_state == State_NeedsAccountInfo || m_state == State_Idle)) {
            SyncAccount();
        }
        return;
    }
    MojLogInfo(m_log, "Account %s enabled", m_accountIdString.c_str());

    if (m_seedAccount.get()) {
        // A token came while the account was disabled: take it up as the seed
        // it is, which reads the record, syncs and starts push.
        boost::shared_ptr<EasAccount> seed = m_seedAccount;
        SetState(State_NeedsAccountInfo);
        SeedAccount(seed);
        return;
    }

    if (m_account) {
        // Carry on from what the account has: SetAccount() works out which
        // step of the handshake, if any, is still to do, and starts it.
        SetState(State_GettingAccount);
        SetAccount(m_account);
    } else {
        SetState(State_NeedsAccountInfo);
    }
    // Idle: syncs now. Otherwise the sync is remembered, and the account is
    // loaded if it has not been.
    SyncAccount();
}

// ---------------------------------------------------------------------------
// The sync schedule and the watch on the account's settings
// ---------------------------------------------------------------------------

namespace {

const char* const kActivityManager = "com.palm.activitymanager";

struct SmartInterval {
    int         minutes;
    const char* text;
};
// "For a smart interval, the interval must be an even multiple of days, 12h,
// 6h, 3h, 1h, 30m, 15m, 10m, or 5m" (activitymanager).
const SmartInterval kSmartIntervals[] = {
    { 5, "5m" }, { 10, "10m" }, { 15, "15m" }, { 30, "30m" }, { 60, "1h" },
    { 180, "3h" }, { 360, "6h" }, { 720, "12h" }, { 1440, "1d" }
};

} // namespace

const char* EasClient::ScheduleInterval(int minutes)
{
    const size_t count = sizeof(kSmartIntervals) / sizeof(kSmartIntervals[0]);
    for (size_t i = 0; i < count; ++i) {
        if (minutes <= kSmartIntervals[i].minutes) {
            return kSmartIntervals[i].text;
        }
    }
    return kSmartIntervals[count - 1].text;
}

std::string EasClient::ScheduledSyncName(const std::string& accountId)
{
    return "EAS scheduled sync/accountId=\"" + accountId + "\"";
}

std::string EasClient::PreferencesWatchName(const std::string& accountId)
{
    return "EAS preferences watch/accountId=\"" + accountId + "\"";
}

void EasClient::CancelActivity(MojServiceRequest::ReplySignal::SlotRef slot, const std::string& name)
{
    try {
        MojObject payload;
        MojErr err = payload.putString("activityName", name.c_str());
        ErrorToException(err);
        slot.cancel();
        SendRequest(slot, kActivityManager, "cancel", payload);
    } catch (const std::exception& e) {
        MojLogWarning(m_log, "cancelling activity %s failed: %s", name.c_str(), e.what());
    }
}

void EasClient::UpdateSyncSchedule()
{
    MojLogTrace(m_log);

    if (!m_account) {
        return;
    }
    const int minutes = m_account->GetSyncIntervalMins();
    if (minutes == m_scheduledSyncMins) {
        return;
    }

    if (minutes == 0) {
        // Push or manual. There may be a schedule from an earlier setting, or
        // from before this process started.
        MojLogInfo(m_log, "No scheduled sync for %s (sync frequency %d)",
                   m_accountIdString.c_str(), m_account->GetSyncFrequency());
        m_scheduledSyncMins = 0;
        m_scheduleSlot.cancel();
        CancelActivity(m_cancelScheduleSlot, ScheduledSyncName(m_accountIdString));
        return;
    }

    const char* const interval = ScheduleInterval(minutes);
    try {
        ActivityBuilder ab;
        ab.SetName(ScheduledSyncName(m_accountIdString).c_str());
        const std::string description = std::string("Scheduled sync every ") + interval;
        ab.SetDescription(description.c_str());
        ab.SetExplicit(true);
        ab.SetPersist(true);
        ab.SetImmediate(true, ActivityBuilder::PRIORITY_LOW);
        ab.SetRequiresInternet(true);

        MojObject schedule;
        MojErr err = schedule.putString("interval", interval);
        ErrorToException(err);

        MojObject params;
        err = params.put("accountId", m_accountId);
        ErrorToException(err);
        ab.SetCallback("palm://com.palm.eas/syncAccount", params);

        MojObject activity = ab.GetActivityObject();
        err = activity.put("schedule", schedule);
        ErrorToException(err);

        MojObject payload;
        err = payload.put("activity", activity);
        ErrorToException(err);
        err = payload.putBool("start", true);
        ErrorToException(err);
        err = payload.putBool("replace", true);
        ErrorToException(err);

        MojLogInfo(m_log, "Scheduling a sync of %s every %s", m_accountIdString.c_str(), interval);
        m_scheduledSyncMins = minutes;
        m_scheduleSlot.cancel();
        SendRequest(m_scheduleSlot, kActivityManager, "create", payload);
    } catch (const std::exception& e) {
        m_scheduledSyncMins = kScheduleUnknown;
        MojLogError(m_log, "scheduling the sync of %s failed: %s", m_accountIdString.c_str(), e.what());
    }
}

MojErr EasClient::ScheduleResponse(MojObject& /*response*/, MojErr errCode)
{
    if (errCode != MojErrNone) {
        // Not scheduled: say so, and ask again the next time the account is set.
        MojLogError(m_log, "the activity manager refused the scheduled sync of %s: %d",
                    m_accountIdString.c_str(), (int)errCode);
        m_scheduledSyncMins = kScheduleUnknown;
    }
    return MojErrNone;
}

void EasClient::UpdatePreferencesWatch()
{
    MojLogTrace(m_log);

    if (!m_account) {
        return;
    }
    const MojInt64 rev = m_account->GetConfigRev();
    if (rev == m_watchedConfigRev) {
        return;
    }

    try {
        ActivityBuilder ab;
        ab.SetName(PreferencesWatchName(m_accountIdString).c_str());
        ab.SetDescription("EAS account preferences watch");
        ab.SetPersist(true);
        ab.SetForeground(true);

        MojDbQuery trigger;
        MojErr err = trigger.from("com.palm.eas.account:1");
        ErrorToException(err);
        err = trigger.where("accountId", MojDbQuery::OpEq, m_accountId);
        ErrorToException(err);
        err = trigger.where("EasConfigRev", MojDbQuery::OpGreaterThan, rev);
        ErrorToException(err);
        ab.SetDatabaseWatchTrigger(trigger);

        MojObject params;
        err = params.put("accountId", m_accountId);
        ErrorToException(err);
        ab.SetCallback("palm://com.palm.eas/accountPreferencesChanged", params);

        MojObject payload;
        err = payload.put("activity", ab.GetActivityObject());
        ErrorToException(err);
        err = payload.putBool("start", true);
        ErrorToException(err);
        err = payload.putBool("replace", true);
        ErrorToException(err);

        m_watchedConfigRev = rev;
        m_prefsWatchSlot.cancel();
        SendRequest(m_prefsWatchSlot, kActivityManager, "create", payload);
    } catch (const std::exception& e) {
        m_watchedConfigRev = kWatchUnknown;
        MojLogError(m_log, "watching the settings of %s failed: %s", m_accountIdString.c_str(), e.what());
    }
}

MojErr EasClient::PreferencesWatchResponse(MojObject& /*response*/, MojErr errCode)
{
    if (errCode != MojErrNone) {
        MojLogError(m_log, "the activity manager refused the settings watch of %s: %d",
                    m_accountIdString.c_str(), (int)errCode);
        m_watchedConfigRev = kWatchUnknown;
    }
    return MojErrNone;
}

MojErr EasClient::ActivityResponse(MojObject& /*response*/, MojErr errCode)
{
    // A cancel of an activity there is none of is refused, and that is as
    // good as done.
    if (errCode != MojErrNone) {
        MojLogDebug(m_log, "activity manager: %d (account %s)", (int)errCode, m_accountIdString.c_str());
    }
    return MojErrNone;
}

void EasClient::ScheduledSyncStarted(MojInt64 activityId)
{
    MojLogTrace(m_log);

    // Given back at once, not when the sync has ended: the activity holds
    // nothing for the sync (no power lock), and one that is never completed
    // never comes again.
    try {
        MojObject payload;
        MojErr err = payload.putInt("activityId", activityId);
        ErrorToException(err);
        err = payload.putBool("restart", true);
        ErrorToException(err);
        m_completeActivitySlot.cancel();
        SendRequest(m_completeActivitySlot, kActivityManager, "complete", payload);
    } catch (const std::exception& e) {
        MojLogError(m_log, "completing the scheduled sync of %s failed: %s",
                    m_accountIdString.c_str(), e.what());
    }
}

void EasClient::PreferencesChanged()
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "The settings of %s changed", m_accountIdString.c_str());

    if (m_state == State_Shutdown || !m_dbInterface) {
        return;
    }
    if (!m_account) {
        // Nothing read yet (a client made for this call): the account is read
        // as for any other request, and SetAccount() goes by its settings.
        CheckQueue();
        return;
    }

    m_preferencesSlot.cancel();
    MojErr err = m_dbInterface->GetAccount(m_preferencesSlot, m_accountId);
    if (err != MojErrNone) {
        MojLogError(m_log, "reading the settings of %s failed: %d", m_accountIdString.c_str(), (int)err);
    }
}

MojErr EasClient::PreferencesResponse(MojObject& response, MojErr errCode)
{
    MojLogTrace(m_log);

    MojObject results;
    MojObject record;
    if (errCode != MojErrNone || !response.get("results", results) || !results.at(0, record)) {
        MojLogError(m_log, "the settings of %s could not be read: %d", m_accountIdString.c_str(), (int)errCode);
        return MojErrNone;
    }
    if (!m_account || m_state == State_Shutdown) {
        return MojErrNone;
    }

    // Only the settings are taken over. The rest of what the client holds
    // (tokens, keys, the state of the handshake) is newer than the record or
    // the same.
    EasAccount stored;
    stored.FromDatabase(record);

    const bool wasPush = m_account->IsPush();
    const bool windowChanged = stored.GetSyncWindow() != m_account->GetSyncWindow();
    MojLogInfo(m_log, "Settings of %s: sync frequency %d -> %d, sync window %d -> %d days",
               m_accountIdString.c_str(), m_account->GetSyncFrequency(), stored.GetSyncFrequency(),
               m_account->GetSyncWindow(), stored.GetSyncWindow());
    m_account->SetSyncFrequency(stored.GetSyncFrequency());
    m_account->SetSyncWindow(stored.GetSyncWindow());
    m_account->SetConfigRev(stored.GetConfigRev());

    if (IsStopped()) {
        // Disabled: the settings are kept for Enable(), which sets the account
        // again and so brings the activities up to date.
        return MojErrNone;
    }

    UpdateSyncSchedule();
    UpdatePreferencesWatch();

    if (!m_account->IsPush()) {
        // No push (any more): a Ping that is out is ended.
        StopPing();
    }
    if (m_state == State_Idle) {
        if (windowChanged) {
            // The window is the filter of every Sync: with a longer one there
            // is mail to fetch now. Push, when it is on, starts after it.
            SyncAccount();
        } else if (m_account->IsPush() && !wasPush) {
            StartPing();
        }
    }
    return MojErrNone;
}

void EasClient::PurgeAccountData()
{
    MojLogTrace(m_log);

    // The account is gone: nothing is to sync it on a schedule any more, and
    // there is no record left to watch.
    CancelActivity(m_cancelScheduleSlot, ScheduledSyncName(m_accountIdString));
    CancelActivity(m_cancelPrefsWatchSlot, PreferencesWatchName(m_accountIdString));
    m_scheduledSyncMins = 0;

    if (!m_dbInterface) {
        return;
    }

    MojLogInfo(m_log, "Purging db8 data for account %s", m_accountIdString.c_str());

    // Look up the account's folders first: com.palm.email.eas is indexed by
    // folderId (not accountId), so the mail has to be deleted per folder.
    // PurgeFoldersResponse() does the mail/folder/account deletes once the folder
    // list is in hand. The client is deliberately left alive by the caller until
    // these complete (the slots own the in-flight requests).
    // A purge asked for again while the folder lookup of the first is out
    // replaces that lookup: no slot may be on two requests.
    m_purgeFoldersSlot.cancel();
    MojErr err = m_dbInterface->GetFolders(m_purgeFoldersSlot, m_accountId);
    if (err != MojErrNone) {
        MojLogError(m_log, "PurgeAccountData: folder lookup failed to issue: %d", (int)err);
        // Still drop the folder + account records so the account does not linger.
        (void)m_dbInterface->DeleteByAccountId(m_delFoldersSlot, _T("com.palm.folder.eas:1"), m_accountId);
        (void)m_dbInterface->DeleteByAccountId(m_delAccountSlot, _T("com.palm.eas.account:1"), m_accountId);
    }
}

MojErr EasClient::PurgeFoldersResponse(MojObject& response, MojErr errCode)
{
    MojLogTrace(m_log);

    std::vector<MojObject> folderIds;
    if (errCode != MojErrNone) {
        MojLogWarning(m_log, "PurgeAccountData: folder lookup failed: %d", (int)errCode);
    } else {
        MojObject results;
        if (response.get("results", results)) {
            for (MojObject::ConstArrayIterator it = results.arrayBegin();
                 it != results.arrayEnd(); ++it) {
                MojObject id;
                if (it->get("_id", id)) {
                    folderIds.push_back(id);
                }
            }
        }
    }

    MojLogInfo(m_log, "Purging %zu folders' mail for account %s",
               folderIds.size(), m_accountIdString.c_str());

    // Mail first (by folderId), then the folders, then the account record.
    (void)m_dbInterface->DeleteEmailsByFolderIds(m_delEmailsSlot, folderIds);
    (void)m_dbInterface->DeleteByAccountId(m_delFoldersSlot, _T("com.palm.folder.eas:1"), m_accountId);
    (void)m_dbInterface->DeleteByAccountId(m_delAccountSlot, _T("com.palm.eas.account:1"), m_accountId);
    return MojErrNone;
}

MojErr EasClient::PurgeResponse(MojObject& response, MojErr errCode)
{
    MojLogTrace(m_log);

    if (errCode != MojErrNone) {
        MojLogWarning(m_log, "Account purge delete failed: %d", (int)errCode);
    } else {
        MojObject count;
        if (response.get("count", count)) {
            MojLogInfo(m_log, "Account purge: deleted %d record(s) for %s",
                       (int)count.intValue(), m_accountIdString.c_str());
        }
    }
    return MojErrNone;
}

void EasClient::LoadFoldersFromDatabase()
{
    MojLogTrace(m_log);

    if (!m_dbInterface) {
        return;
    }

    MojLogInfo(m_log, "Loading folders from db for account %s", m_accountIdString.c_str());
    m_loadFoldersSlot.cancel();  // as in GetAccountFromDatabase(): one request per slot
    MojErr err = m_dbInterface->GetFolders(m_loadFoldersSlot, m_accountId);
    if (err != MojErrNone) {
        MojLogError(m_log, "LoadFoldersFromDatabase failed to issue request: %d", (int)err);
        // Nothing was read, and it is not asked for again. A sync that waited
        // for the folders runs on what the client has - with no folders
        // QueueSyncCommands() ends at once - rather than wedging the client.
        // (Not through RunDeferredSyncs(): SyncAccount() and SyncFolder() call
        // this function.)
        m_foldersLoaded = true;
        if (m_state == State_Idle) {
            m_foldersToSync.clear();
            if (m_syncAfterFolderSync) {
                m_syncAfterFolderSync = false;
                SetState(State_Syncing);
                QueueSyncCommands();
            } else {
                CheckQueue();
            }
        }
    }
}

MojErr EasClient::LoadFoldersResponse(MojObject& response, MojErr errCode)
{
    MojLogTrace(m_log);

    size_t duplicates = 0;
    if (errCode != MojErrNone) {
        MojLogError(m_log, "GetFolders failed: %d", (int)errCode);
    } else {
        MojObject results;
        if (response.get("results", results)) {
            for (MojObject::ConstArrayIterator it = results.arrayBegin();
                 it != results.arrayEnd(); ++it) {
                EasFolder folder;
                if (folder.FromDatabase(*it) != MojErrNone || folder.GetServerId().empty()) {
                    continue;
                }
                // One record per server folder. A database written by a build
                // that did not de-duplicate FolderSync can hold several records
                // for the same serverId; the server keeps a single sync state per
                // collection, so syncing each of them makes every key but one
                // invalid, over and over. Work with the last record only, which
                // is also the one FolderSyncCommand's serverId map resolves to.
                bool replaced = false;
                for (size_t i = 0; i < m_folders.size(); ++i) {
                    if (m_folders[i].GetServerId() == folder.GetServerId()) {
                        m_folders[i] = folder;
                        replaced = true;
                        ++duplicates;
                        break;
                    }
                }
                if (!replaced) {
                    m_folders.push_back(folder);
                }
            }
        }
        if (duplicates > 0) {
            MojLogWarning(m_log, "Ignored %zu duplicate folder records for account %s",
                          duplicates, m_accountIdString.c_str());
        }
        MojLogInfo(m_log, "Loaded %zu folders from db for account %s",
                   m_folders.size(), m_accountIdString.c_str());
    }

    // Folder working set is now populated (or the account has none, or they
    // could not be read: either way it is not asked for again) — run what was
    // waiting for it: the sync of the account, or of single folders.
    m_foldersLoaded = true;
    if (m_state == State_Idle) {
        RunDeferredSyncs();
    }
    return MojErrNone;
}

void EasClient::GetAccountFromDatabase()
{
    MojLogTrace(m_log);
    MojLogInfo(m_log, "Fetching account %s from database", m_accountIdString.c_str());

    if (!m_dbInterface) {
        MojLogError(m_log, "No database interface available");
        SetState(State_Error);
        return;
    }

    // A lookup that is still on its way is replaced by this one. A slot must
    // not be connected to two requests (db8 links it into both signals' lists
    // and corrupts them), and a seed can arrive while the lookup a queued
    // command or an earlier seed started is unanswered.
    m_getAccountSlot.cancel();
    MojErr err = m_dbInterface->GetAccount(m_getAccountSlot, m_accountId);
    if (err != MojErrNone) {
        MojLogError(m_log, "GetAccountFromDatabase failed to issue request: %d", (int)err);
        SetState(State_Error);
    }
}

MojErr EasClient::GetAccountResponse(MojObject& response, MojErr errCode)
{
    MojLogTrace(m_log);

    if (errCode != MojErrNone) {
        MojLogError(m_log, "GetAccount failed: %d", (int)errCode);
        SetState(State_Error);
        return MojErrNone;
    }

    MojObject results;
    MojObject accountObj;
    bool found = false;
    if (response.get("results", results)) {
        found = results.at(0, accountObj);
    }

    // Seed/refresh path (SeedAccount): a fresh account carrying new credentials is
    // waiting to be merged with whatever is already in the database, so the save
    // updates in place (no duplicate rows) and an already-provisioned account does
    // not re-run the whole OPTIONS/Provision/FolderSync handshake on a refresh.
    if (m_seedAccount.get()) {
        boost::shared_ptr<EasAccount> seed = m_seedAccount;
        m_seedAccount.reset();

        if (found) {
            // Existing record: keep its _id/_rev + provisioning and apply only the
            // refreshed bearer token (plus server/device if the seed supplied them).
            boost::shared_ptr<EasAccount> merged(new EasAccount());
            merged->FromDatabase(accountObj);
            if (!seed->GetAccessToken().empty())  merged->SetAccessToken(seed->GetAccessToken());
            if (seed->GetTokenExpiry() > 0)       merged->SetTokenExpiry(seed->GetTokenExpiry());
            if (!seed->GetRefreshToken().empty()) merged->SetRefreshToken(seed->GetRefreshToken());
            if (!seed->GetServerUrl().empty())    merged->SetServerUrl(seed->GetServerUrl());
            if (!seed->GetUsername().empty())     merged->SetUsername(seed->GetUsername());
            if (!seed->GetDeviceId().empty())     merged->SetDeviceId(seed->GetDeviceId());
            if (!seed->GetDeviceType().empty())   merged->SetDeviceType(seed->GetDeviceType());

            MojLogInfo(m_log, "Refreshing existing account %s (token updated in place, no re-provision)",
                       m_accountIdString.c_str());
            SetAccount(merged);        // already provisioned -> SetAccount() -> State_Idle
            SaveAccountToDatabase();   // persist the refreshed token in place (_id/_rev kept)

            if (m_folders.empty()) {
                // Cold client (fresh process after a restart): the account is
                // provisioned in db but our in-memory folder working set is empty,
                // so a straight sync/ping would have nothing to act on ("no folders
                // to monitor"). Reload the folders from db8 — an incremental
                // FolderSync would return only changes (not the full list) and a
                // full one would duplicate rows — then sync + push.
                m_syncAfterFolderSync = true;
                LoadFoldersFromDatabase();
            } else if (m_state == State_Idle) {
                // Warm client: folders already in memory (same process just got a
                // token refresh) — kick a sync so mail comes down and, in push mode,
                // DirectPush resumes with the new token.
                SyncAccount();
            }
        } else {
            MojLogInfo(m_log, "Seeding new account %s (first login)", m_accountIdString.c_str());
            seed->SetAccountId(m_accountId);
            // Pull mail (and start push) as soon as the initial FolderSync lands,
            // rather than waiting for an external syncAccount call.
            m_syncAfterFolderSync = true;
            SetAccount(seed);          // no record yet -> full OPTIONS/Provision/FolderSync
        }
        return MojErrNone;
    }

    if (!found) {
        MojLogError(m_log, "Account %s not found in database (first login — creating fresh record)",
                    m_accountIdString.c_str());
        // No eas.account record yet (this is the account's first ever CheckQueue
        // pass, e.g. right after accountCreated). Start from a blank account tied
        // to this accountId rather than erroring out — SaveAccountToDatabase()
        // will create the record on the first successful OPTIONS/Provision step.
        boost::shared_ptr<EasAccount> account(new EasAccount());
        account->SetAccountId(m_accountId);
        SetAccount(account);
        return MojErrNone;
    }

    boost::shared_ptr<EasAccount> account(new EasAccount());
    account->FromDatabase(accountObj);
    SetAccount(account);

    if ((m_syncAfterFolderSync || !m_foldersToSync.empty()) && m_state == State_Idle) {
        // A syncAccount or syncFolder came in while the account was being
        // loaded (see SyncAccount()) and the stored account needs no handshake.
        // As after a seed: a client that has no folders yet reads them first,
        // then syncs.
        if (m_folders.empty()) {
            LoadFoldersFromDatabase();
        } else {
            RunDeferredSyncs();
        }
    }

    return MojErrNone;
}

void EasClient::SeedAccount(const boost::shared_ptr<EasAccount>& account)
{
    MojLogTrace(m_log);

    // Look up any existing eas.account record for this accountId FIRST, so a repeat
    // seed — another accountCreated, or an accountUpdated token refresh — updates
    // the one record in place instead of creating a duplicate (a db8 put with no
    // _id always creates a new row). The fresh server/token travel on `account`;
    // GetAccountResponse() merges them onto the loaded record when one exists
    // (keeping its _id/_rev and OPTIONS/Provision/FolderSync state so we do not
    // re-provision), or uses `account` as-is for a genuine first login. The record
    // is created on the first SaveAccountToDatabase() during that handshake.
    if (m_state == State_Shutdown) {
        MojLogInfo(m_log, "Seed for %s ignored: the client is shut down", m_accountIdString.c_str());
        return;
    }
    m_seedAccount = account;
    if (m_state == State_Disabled) {
        // Not now. Enable() takes it up (see there).
        MojLogInfo(m_log, "Seed for %s kept: the account is disabled", m_accountIdString.c_str());
        return;
    }
    // A Ping that is out carries the token this seed replaces, and the client
    // leaves the state its answer is waited in: end it. Push starts again
    // after the sync the seed leads to.
    InterruptPing();
    SetState(State_GettingAccount);
    GetAccountFromDatabase();

    // Independently (does not touch the sync state machine): make sure this
    // account advertises the CALENDAR, CONTACTS and REMOTECONTACTS capabilities so
    // the Calendar/Contacts apps surface its data and GAL works in Compose. No-ops
    // if they are already present.
    EnsurePimCapabilities();
}

void EasClient::SeedAccountWithCredentials(const boost::shared_ptr<EasAccount>& account)
{
    MojLogTrace(m_log);

    if (m_state == State_Shutdown) {
        return;
    }

    // Hold the (tokenless) account and ask the Accounts service for the bearer
    // token it stored in its keystore at createAccount time. ReadCredentialsResponse
    // injects the token and seeds the handshake.
    m_credentialsAccount = account;

    MojObject payload;
    payload.put("accountId", m_accountId);
    payload.putString("name", _T("common"));

    MojLogInfo(m_log, "Fetching credentials from Accounts service for account %s",
               m_accountIdString.c_str());
    try {
        m_readCredsSlot.cancel();  // an earlier request not answered yet is replaced
        SendRequest(m_readCredsSlot, "com.palm.service.accounts", "readCredentials", payload);
    } catch (const std::exception& e) {
        MojLogError(m_log, "readCredentials request failed to send: %s", e.what());
        m_credentialsAccount.reset();
        SetAccountError(MailError::INTERNAL_ERROR, "Could not request account credentials");
    }
}

MojErr EasClient::ReadCredentialsResponse(MojObject& response, MojErr errCode)
{
    MojLogTrace(m_log);

    if (errCode != MojErrNone) {
        MojLogError(m_log, "readCredentials failed: %d", (int)errCode);
        m_credentialsAccount.reset();
        SetAccountError(MailError::INTERNAL_ERROR, "Could not read account credentials");
        return MojErrNone;
    }

    // Reply shape: { returnValue: true, credentials: { accessToken: "...", ... } }
    std::string accessToken, refreshToken;
    MojObject credentials;
    if (response.get("credentials", credentials)) {
        (void) GetNonEmptyString(credentials, "accessToken", accessToken);
        (void) GetNonEmptyString(credentials, "refreshToken", refreshToken);
    }

    boost::shared_ptr<EasAccount> account = m_credentialsAccount;
    m_credentialsAccount.reset();

    if (accessToken.empty() || !account) {
        MojLogError(m_log, "readCredentials: no access token in credentials");
        SetAccountError(MailError::INTERNAL_ERROR, "No access token in account credentials");
        return MojErrNone;
    }

    account->SetAccessToken(accessToken);
    if (!refreshToken.empty()) {
        account->SetRefreshToken(refreshToken);
    }

    MojLogInfo(m_log, "Credentials fetched; seeding account %s", m_accountIdString.c_str());
    SeedAccount(account);
    return MojErrNone;
}

void EasClient::EnsurePimCapabilities()
{
    MojLogTrace(m_log);

    if (m_accountId.undefined()) {
        return;
    }

    // Ask the Accounts service for the account record (templateId +
    // capabilityProviders). GetAccountInfoResponse decides whether a modifyAccount
    // is needed. This is best-effort: any failure is logged and ignored.
    MojObject payload;
    payload.put("accountId", m_accountId);
    try {
        // Every seed asks; an earlier request not answered yet is replaced.
        m_getAccountInfoSlot.cancel();
        SendRequest(m_getAccountInfoSlot, "com.palm.service.accounts", "getAccountInfo", payload);
    } catch (const std::exception& e) {
        MojLogWarning(m_log, "EnsurePimCapabilities: getAccountInfo send failed: %s", e.what());
    }
}

MojErr EasClient::GetAccountInfoResponse(MojObject& response, MojErr errCode)
{
    MojLogTrace(m_log);

    if (errCode != MojErrNone) {
        // Account may not exist yet (first login, before createAccount completes);
        // a later seed will retry. Nothing to do here.
        MojLogInfo(m_log, "getAccountInfo unavailable (%d); skipping GAL capability check",
                   (int)errCode);
        return MojErrNone;
    }

    // Reply shape: { returnValue: true, result: { templateId, capabilityProviders:[...] } }
    MojObject account;
    if (!response.get("result", account)) {
        account = response;
    }

    // Capabilities we want present (besides MAIL, which the account always has).
    // Each maps to a provider id "<templateId>.<suffix>" declared in the account
    // template (com.palm.eas / com.palm.eas.bridge).
    struct WantedCap { const char* capability; const char* suffix; };
    static const WantedCap kWanted[] = {
        { "CALENDAR",       "calendar" },
        { "CONTACTS",       "contacts" },
        { "REMOTECONTACTS", "remotecontacts" },
    };
    const size_t kWantedCount = sizeof(kWanted) / sizeof(kWanted[0]);
    bool present[sizeof(kWanted) / sizeof(kWanted[0])] = { false };

    MojObject providers;
    MojObject newProviders(MojObject::TypeArray);
    if (account.get("capabilityProviders", providers)) {
        for (MojObject::ConstArrayIterator it = providers.arrayBegin();
             it != providers.arrayEnd(); ++it) {
            std::string cap;
            if (GetNonEmptyString(*it, "capability", cap)) {
                for (size_t i = 0; i < kWantedCount; ++i) {
                    if (cap == kWanted[i].capability) {
                        present[i] = true;
                    }
                }
            }
            std::string id;
            if (GetNonEmptyString(*it, "id", id)) {
                // Carry the existing provider ids forward — modifyAccount replaces
                // the whole set, so dropping them would disable MAIL.
                MojObject p;
                p.putString("id", id.c_str());
                newProviders.push(p);
            }
        }
    }

    bool allPresent = true;
    for (size_t i = 0; i < kWantedCount; ++i) {
        if (!present[i]) { allPresent = false; }
    }
    if (allPresent) {
        MojLogInfo(m_log, "PIM capabilities already present for account %s", m_accountIdString.c_str());
        return MojErrNone;
    }

    // Derive each missing provider id from the templateId (both the com.palm.eas and
    // com.palm.eas.bridge templates name providers "<templateId>.<suffix>").
    std::string templateId;
    if (!GetNonEmptyString(account, "templateId", templateId)) {
        MojLogWarning(m_log, "getAccountInfo: no templateId; cannot add PIM capabilities");
        return MojErrNone;
    }

    std::string added;
    for (size_t i = 0; i < kWantedCount; ++i) {
        if (present[i]) { continue; }
        std::string pid = templateId + "." + kWanted[i].suffix;
        MojObject p;
        p.putString("id", pid.c_str());
        newProviders.push(p);
        if (!added.empty()) { added += ", "; }
        added += kWanted[i].capability;
    }

    MojObject object;
    object.put("capabilityProviders", newProviders);
    MojObject payload;
    payload.put("accountId", m_accountId);
    payload.put("object", object);

    MojLogInfo(m_log, "Adding PIM capabilities [%s] to account %s so Calendar/Contacts/GAL surface it",
               added.c_str(), m_accountIdString.c_str());
    try {
        m_modifyCapsSlot.cancel();
        SendRequest(m_modifyCapsSlot, "com.palm.service.accounts", "modifyAccount", payload);
    } catch (const std::exception& e) {
        MojLogWarning(m_log, "EnsurePimCapabilities: modifyAccount send failed: %s", e.what());
    }
    return MojErrNone;
}

MojErr EasClient::ModifyCapabilitiesResponse(MojObject& response, MojErr errCode)
{
    MojLogTrace(m_log);

    if (errCode != MojErrNone) {
        MojString err;
        response.stringValue(err);
        MojLogWarning(m_log, "modifyAccount (add PIM capabilities) failed: %d (%s)",
                      (int)errCode, err.data());
    } else {
        MojLogInfo(m_log, "PIM capabilities added for account %s; Calendar/Contacts/GAL now surface it",
                   m_accountIdString.c_str());
    }
    return MojErrNone;
}

void EasClient::SaveAccountToDatabase()
{
    MojLogTrace(m_log);

    if (!m_dbInterface || !m_account) {
        return;
    }
    if (m_state == State_Shutdown) {
        // The account may just have been deleted: a command that still comes
        // back must not write its record again.
        return;
    }

    // Only one save may be in flight at a time. The handshake fires several saves
    // in quick succession (OPTIONS/Provision/FolderSync), and until the first one
    // comes back we don't yet have the record's _id — issuing them all in parallel
    // would make db8 create a new record for each (duplicate account rows). Coalesce
    // any request that arrives while a save is pending into one follow-up.
    if (m_saveInFlight) {
        m_saveAgain = true;
        return;
    }

    MojObject accountObj;
    MojErr err = m_account->ToDatabase(accountObj);
    if (err != MojErrNone) {
        MojLogError(m_log, "Failed to serialize account for database: %d", (int)err);
        return;
    }

    // Alternate between the two save slots so the coalesced follow-up (issued
    // from inside SaveAccountResponse) never re-arms the slot that is still
    // dispatching the current response.
    m_saveInFlight = true;
    m_saveSlot2 = !m_saveSlot2;
    err = m_dbInterface->SaveAccount(m_saveSlot2 ? m_saveAccountSlot2 : m_saveAccountSlot,
                                     accountObj);
    if (err != MojErrNone) {
        m_saveInFlight = false;
        MojLogError(m_log, "SaveAccountToDatabase failed to issue request: %d", (int)err);
    }
}

MojErr EasClient::SaveAccountResponse(MojObject& response, MojErr errCode)
{
    MojLogTrace(m_log);

    m_saveInFlight = false;

    if (errCode != MojErrNone) {
        MojLogError(m_log, "SaveAccount failed: %d", (int)errCode);
    } else if (m_account) {
        // Capture the _id (first save only — ToDatabase omits it until we have
        // one, so the first put created the record) and the _rev (every save —
        // db8 bumps it on each write and rejects the next put with -3960 unless it
        // carries the current rev). Both keep subsequent saves updating the single
        // record in place instead of creating duplicates or failing.
        MojObject results;
        MojObject result;
        if (response.get("results", results) && results.at(0, result)) {
            MojObject id;
            if (m_account->GetId().undefined() && result.get("id", id)) {
                m_account->SetId(id);
            }
            MojObject rev;
            if (result.get("rev", rev)) {
                m_account->SetRev(rev);
            }
        }
        MojLogDebug(m_log, "Account saved to database");
    }

    // Flush a single coalesced save for any request that arrived while this one
    // was in flight. It now carries the _id captured above, so it updates the
    // existing record in place rather than creating another.
    if (m_saveAgain) {
        m_saveAgain = false;
        SaveAccountToDatabase();
    }
    return MojErrNone;
}

void EasClient::RunOptionsCommand()
{
    MojLogTrace(m_log);
    QueueCommand(CreateOptionsCommand());
}

void EasClient::RunProvisionCommand()
{
    MojLogTrace(m_log);
    QueueCommand(CreateProvisionCommand());
}

void EasClient::RunFolderSyncCommand()
{
    MojLogTrace(m_log);
    QueueCommand(CreateFolderSyncCommand());
}

MojRefCountedPtr<EasCommand> EasClient::CreateOptionsCommand()
{
    return MojRefCountedPtr<EasCommand>(new OptionsCommand(*this));
}

MojRefCountedPtr<EasCommand> EasClient::CreateProvisionCommand()
{
    return MojRefCountedPtr<EasCommand>(new ProvisionCommand(*this));
}

MojRefCountedPtr<EasCommand> EasClient::CreateFolderSyncCommand()
{
    return MojRefCountedPtr<EasCommand>(new FolderSyncCommand(*this));
}

MojRefCountedPtr<SyncCommand> EasClient::CreateSyncCommand(const MojObject& folderId)
{
    return MojRefCountedPtr<SyncCommand>(new SyncCommand(*this, folderId));
}

MojRefCountedPtr<PingCommand> EasClient::CreatePingCommand()
{
    return MojRefCountedPtr<PingCommand>(new PingCommand(*this));
}

void EasClient::QueueSyncCommands()
{
    MojLogTrace(m_log);

    if (m_folders.empty()) {
        MojLogInfo(m_log, "QueueSyncCommands: no folders known, nothing to sync");
        if (m_state == State_Syncing) {
            SetState(State_Idle);
            StartPing();
        }
        return;
    }

    for (size_t i = 0; i < m_folders.size(); ++i) {
        const EasFolder& folder = m_folders[i];

        // Email/Calendar/Contacts/Tasks are wired end-to-end (EasEmailAdapter,
        // EasEventAdapter, EasContactAdapter, EasTaskAdapter + their db8 kinds).
        // Notes have no adapter, and folders whose type doesn't map to a class
        // ("") would store a raw, kind-less item the db rejects with -3969
        // ("invalid json") and fail the whole batch, so those are still skipped.
        const std::string collectionClass = folder.GetCollectionClass();
        if (collectionClass != "Email" && collectionClass != "Calendar" &&
            collectionClass != "Contacts" && collectionClass != "Tasks") {
            continue;
        }

        MojRefCountedPtr<SyncCommand> cmd = CreateSyncCommand(folder.GetId());
        cmd->SetFolderServerId(folder.GetServerId());
        cmd->SetCollectionClass(folder.GetCollectionClass());
        cmd->SetSyncKey(folder.GetSyncKey());
        // Apply the account's "Show Email" window preference (syncWindowDays) to the
        // sync filter instead of leaving it at the hardcoded 3-day default. The
        // per-class legality clamp in SyncCommand::GenerateOptions() still protects
        // Calendar/Tasks/Contacts, so a wide email window won't break those.
        if (m_account) {
            MojLogInfo(m_log, "QueueSync %s: applying syncWindowDays=%d",
                       folder.GetCollectionClass().c_str(), m_account->GetSyncWindow());
            cmd->SetFilterType(SyncCommand::FilterTypeForDays(m_account->GetSyncWindow()));
        }
        QueueCommand(cmd);
    }
}

void EasClient::QueuePingCommand()
{
    MojLogTrace(m_log);

    // Monitor the same collection classes we sync (see QueueSyncCommands).
    // Notes and unmapped folder types ("") aren't synced, and a class the
    // server doesn't expect in a Ping request trips a "Ping syntax/param
    // error", so those are excluded here too.
    std::vector<size_t> watched;
    for (size_t i = 0; i < m_folders.size(); ++i) {
        const std::string collectionClass = m_folders[i].GetCollectionClass();
        if (collectionClass == "Email" || collectionClass == "Calendar" ||
            collectionClass == "Contacts" || collectionClass == "Tasks") {
            watched.push_back(i);
        }
    }

    if (watched.empty()) {
        // Nothing to watch. A Ping without folders is an error to the server
        // and was one to the command; it is not a failure of push, there is
        // just nothing to wait for until the account has folders.
        MojLogInfo(m_log, "No folders to watch for %s, no ping", m_accountIdString.c_str());
        m_pingActive = false;
        if (m_state == State_Pinging) {
            SetState(State_Idle);
        }
        return;
    }

    MojRefCountedPtr<PingCommand> cmd = CreatePingCommand();
    cmd->SetHeartbeatInterval(m_pingHeartbeat);
    for (size_t i = 0; i < watched.size(); ++i) {
        cmd->AddFolder(m_folders[watched[i]].GetServerId(),
                       m_folders[watched[i]].GetCollectionClass());
    }
    m_pingCommand = cmd;
    m_pingStartedAt = MonotonicSeconds();
    QueueCommand(cmd);
}

void EasClient::CancelPingCommand()
{
    MojLogTrace(m_log);

    if (m_pingCommand.get()) {
        // Stops the long poll on its worker thread within about a second (see
        // EasNetworkCommand::AbortTransfer()); the command then completes on
        // the main loop like any other.
        m_pingCommand->Cancel();
        m_pingCommand.reset();
    }
}

void EasClient::OptionsSuccess(float version, const std::string& serverType, bool searchSupported)
{
    MojLogInfo(m_log, "Options success: version %.1f, serverType %s, search %s",
               version, serverType.c_str(), searchSupported ? "yes" : "no");

    // Convert version to string (e.g., 12.1)
    char versionStr[16];
    snprintf(versionStr, sizeof(versionStr), "%.1f", version);
    m_protocolVersion = versionStr;

    // Save to account
    if (m_account) {
        m_account->SetProtocolVersion(m_protocolVersion);
        SaveAccountToDatabase();
    }

    if (IsStopped()) {
        return;
    }

    // Move to next state
    if (m_policyKey.empty()) {
        SetState(State_NeedsProvision);
    } else {
        SetState(State_NeedsFolderSync);
    }
    CheckQueue();
}

void EasClient::ProvisionSuccess(const std::string& policyKey)
{
    MojLogInfo(m_log, "Provision success: policyKey %s", policyKey.c_str());

    m_policyKey = policyKey;

    // Save to account
    if (m_account) {
        m_account->SetPolicyKey(m_policyKey);
        SaveAccountToDatabase();
    }

    if (IsStopped()) {
        return;
    }

    // Move to folder sync
    SetState(State_NeedsFolderSync);
    CheckQueue();
}

void EasClient::FolderSyncSuccess(const std::string& syncKey,
                                    const std::vector<EasFolder>& folders)
{
    MojLogInfo(m_log, "FolderSync success: syncKey %s, %zu folders",
               syncKey.c_str(), folders.size());

    m_folderSyncKey = syncKey;

    // Track folders in memory for QueueSyncCommands()/SyncFolder()/ping folder
    // list. FolderSyncCommand::SaveFoldersToDatabase() already put these to db8
    // itself (it owns the folder objects/kind knowledge); this just keeps
    // EasClient's own working set in sync. See the m_folders comment in
    // EasClient.h for the known update/delete-tracking gap.
    for (size_t i = 0; i < folders.size(); ++i) {
        MojLogInfo(m_log, "  Folder: %s (%s)", folders[i].GetDisplayName().c_str(),
                   folders[i].GetServerId().c_str());
        // Update-or-append by serverId. A re-prime (FolderSync from 0) re-reports
        // every folder; a blind push_back would double the in-memory working set and
        // make QueueSyncCommands() sync each folder twice. Replace an existing entry
        // in place (keeps the set unique) instead.
        bool replaced = false;
        for (size_t j = 0; j < m_folders.size(); ++j) {
            if (m_folders[j].GetServerId() == folders[i].GetServerId()) {
                m_folders[j] = folders[i];
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            m_folders.push_back(folders[i]);
        }
    }

    // Resolve the EAS default folders to the mail account's special-folder
    // pointers (inbox/drafts/sent/trash/outbox). The email app reads these to
    // render the folder list and route messages; without inboxFolderId the
    // account shows no folders. The folders now carry their db8 _ids (captured in
    // FolderSyncCommand::SaveFoldersResponse).
    if (m_account) {
        m_account->SetFolderSyncKey(m_folderSyncKey);
        for (size_t i = 0; i < folders.size(); ++i) {
            const MojObject& id = folders[i].GetId();
            if (id.undefined()) {
                continue;
            }
            switch (folders[i].GetType()) {
                case EasFolderType::DefaultInbox:   m_account->SetInboxFolderId(id);  break;
                case EasFolderType::DefaultDrafts:  m_account->SetDraftsFolderId(id); break;
                case EasFolderType::DefaultSent:    m_account->SetSentFolderId(id);   break;
                case EasFolderType::DefaultDeleted: m_account->SetTrashFolderId(id);  break;
                case EasFolderType::DefaultOutbox:  m_account->SetOutboxFolderId(id); break;
                default: break;
            }
        }
        SaveAccountToDatabase();
    }

    m_foldersLoaded = true;
    if (IsStopped()) {
        return;
    }

    // Move to idle
    SetState(State_Idle);

    // A seed/refresh, a syncAccount or a syncFolder asked for a sync once the
    // folder list was in hand (first login, or a cold client that just
    // repopulated m_folders). Pull mail now; CommandComplete() then starts
    // DirectPush when the account is in push mode. Otherwise run what is queued.
    RunDeferredSyncs();
}

void EasClient::FolderSyncKeyInvalid()
{
    MojLogWarning(m_log, "FolderSync key refused by the server, starting from 0");

    m_folderSyncKey = "0";
    if (m_account) {
        m_account->SetFolderSyncKey(m_folderSyncKey);
    }
}

void EasClient::FolderSyncRequired()
{
    MojLogInfo(m_log, "FolderSync required - folder hierarchy changed");

    if (IsStopped()) {
        return;
    }

    if (m_pingActive && TakePingResult()) {
        // It was a Ping that said so (status 7). That Ping is answered - it
        // used to stay "active" with nothing on the wire, which kept every
        // later StartPing() from sending one - and with the new folder list
        // the account is synced, after which push starts again.
        m_syncAfterFolderSync = true;
    }

    // Reset folder sync key to force full re-sync
    m_folderSyncKey = "0";
    if (m_account) {
        m_account->SetFolderSyncKey(m_folderSyncKey);
    }

    SetState(State_NeedsFolderSync);
    CheckQueue();
}

void EasClient::SyncComplete(const std::string& folderId,
                              const std::string& newSyncKey,
                              const std::vector<MojObject>& adds,
                              const std::vector<MojObject>& changes,
                              const std::vector<std::string>& deletes,
                              bool moreAvailable)
{
    MojLogInfo(m_log, "Sync complete for folder %s: %zu adds, %zu changes, %zu deletes",
               folderId.c_str(), adds.size(), changes.size(), deletes.size());

    // Actual db8 persistence (PutItems/DeleteItemByServerId) happens inside
    // SyncCommand itself, BEFORE it calls this — see SyncCommand::ProcessSyncResponse
    // in SyncCommand.cpp. It owns its own MojDbClient::Signal::Slot members (same
    // convention as mojomail-imap's SyncEmailsCommand), which is the only safe
    // place for them: the command instance is guaranteed to stay alive for the
    // whole async round trip (held by CommandManager until Complete()), whereas
    // EasClient is long-lived and could have several syncs from different folders
    // in flight at once — sharing one slot across concurrent async calls would be
    // a use-after-free/re-entrancy hazard.

    // Track the new sync key on the in-memory folder record so the next
    // SyncFolder()/QueueSyncCommands() pass resumes instead of restarting.
    EasFolder* folder = NULL;
    for (size_t i = 0; i < m_folders.size(); ++i) {
        if (m_folders[i].GetServerId() == folderId) {
            m_folders[i].SetSyncKey(newSyncKey);
            folder = &m_folders[i];
            break;
        }
    }

    // If more available, queue another sync for this folder right away.
    if (moreAvailable && folder) {
        MojLogInfo(m_log, "More items available, queueing another sync for folder %s", folderId.c_str());
        MojRefCountedPtr<SyncCommand> cmd = CreateSyncCommand(folder->GetId());
        cmd->SetFolderServerId(folder->GetServerId());
        cmd->SetCollectionClass(folder->GetCollectionClass());
        cmd->SetSyncKey(newSyncKey);
        // Keep the same window filter across every window of this collection. A
        // continuation that dropped back to the default FilterType would send an
        // inconsistent Options block mid-progression and trip a Sync protocol error.
        if (m_account) {
            cmd->SetFilterType(SyncCommand::FilterTypeForDays(m_account->GetSyncWindow()));
        }
        QueueCommand(cmd);
    }
}

void EasClient::SyncKeyInvalid(const std::string& folderId)
{
    MojLogWarning(m_log, "Sync key invalid for folder %s, need to re-sync",
                  folderId.c_str());

    // Forget the key in memory; SyncCommand stores "0" on the folder record. The
    // next sync of this folder then primes the collection again.
    for (size_t i = 0; i < m_folders.size(); ++i) {
        if (m_folders[i].GetServerId() == folderId) {
            m_folders[i].SetSyncKey("0");
        }
    }
}

void EasClient::PingNoChanges()
{
    MojLogInfo(m_log, "Ping: no changes detected");

    if (!TakePingResult()) {
        return;
    }

    // "No changes" is what a heartbeat that ran out is answered with. A server
    // (or something in between: an empty 200 counts as this too) that gives it
    // at once would be asked again at once, for ever: the next Ping waits.
    if (m_pingQuickReturns > 0 && m_pingQuickReturns < kPingQuickLimit) {
        m_pingQuickReturns = kPingQuickLimit;
    }

    // The client is idle now. The next Ping is sent when this one has
    // completed: CommandComplete() -> StartPing(). (The step was commented
    // out here, so push ended after the first quiet heartbeat.)
}

void EasClient::PingChangesDetected(const std::vector<std::string>& folderIds)
{
    MojLogInfo(m_log, "Ping: changes detected in %zu folders", folderIds.size());

    for (size_t i = 0; i < folderIds.size(); ++i) {
        MojLogInfo(m_log, "  Changed folder: %s", folderIds[i].c_str());
    }

    if (!TakePingResult()) {
        return;
    }

    // Sync the folders that changed; when the last Sync has completed the
    // client is idle again and CommandComplete() sends the next Ping. (The
    // syncs were commented out here: a change was noticed and never fetched,
    // and the next Ping was answered at once with the same change.)
    std::vector<size_t> changed;
    bool unknown = false;
    for (size_t i = 0; i < folderIds.size(); ++i) {
        bool found = false;
        for (size_t j = 0; j < m_folders.size(); ++j) {
            if (m_folders[j].GetServerId() == folderIds[i]) {
                found = true;
                if (std::find(changed.begin(), changed.end(), j) == changed.end()) {
                    changed.push_back(j);
                }
                break;
            }
        }
        unknown = unknown || !found;
    }

    if (unknown) {
        // A folder this client has never heard of: the list is out of date.
        // Fetch what changed in it, then sync the account, which takes the
        // new folder and the known ones with it.
        m_syncAfterFolderSync = true;
        SetState(State_NeedsFolderSync);
        CheckQueue();
        return;
    }

    if (changed.empty()) {
        // "Changes" without saying where: look everywhere.
        SyncAccount();
        return;
    }

    SetState(State_Syncing);
    for (size_t i = 0; i < changed.size(); ++i) {
        QueueFolderSync(changed[i]);
    }
}

void EasClient::PingFailed(MailError::ErrorCode error, const std::string& text)
{
    if (!m_pingActive) {
        return;
    }
    m_pingActive = false;
    m_pingCommand.reset();
    if (m_state == State_Pinging) {
        SetState(State_Idle);
    }

    ++m_pingFailures;
    MojLogWarning(m_log, "Ping for %s failed (%d in a row): %s",
                  m_accountIdString.c_str(), m_pingFailures, text.c_str());

    if (error != MailError::CONNECTION_FAILED && m_pingFailures >= kPingMaxFailures) {
        // The server answers and keeps refusing. Stop asking, and say so on
        // the account. Syncing is not touched: the client stays idle, and the
        // next sync that ends tries push again (StartPing()), once.
        MojLogError(m_log, "Push for %s stopped after %d failed pings",
                    m_accountIdString.c_str(), m_pingFailures);
        m_pushWanted = false;
        if (m_account) {
            m_account->SetHasError(true);
            m_account->SetErrorText(text);
            m_pushErrorReported = true;
            SaveAccountToDatabase();
        }
        return;
    }

    // No connection (the usual case: the network went away), or not refused
    // often enough to give up: again after a wait that doubles each time.
    SchedulePingRetry();
}

void EasClient::PingHeartbeatChanged(int seconds)
{
    if (seconds > 0) {
        MojLogInfo(m_log, "Ping heartbeat for %s is now %d s", m_accountIdString.c_str(), seconds);
        m_pingHeartbeat = seconds;
    }
}

void EasClient::SetAccountError(MailError::ErrorCode errorCode, const std::string& errorText)
{
    MojLogError(m_log, "Account error: %d - %s", errorCode, errorText.c_str());

    // No Ping is waited for in State_Error.
    InterruptPing();

    if (m_account) {
        m_account->SetHasError(true);
        m_account->SetErrorText(errorText);
        SaveAccountToDatabase();
    }

    if (!IsStopped()) {
        SetState(State_Error);
    }
}

void EasClient::ClearAccountError()
{
    MojLogInfo(m_log, "Clearing account error");

    if (m_account) {
        m_account->SetHasError(false);
        m_account->SetErrorText("");
        SaveAccountToDatabase();
    }

    if (m_state == State_Error) {
        SetState(State_Idle);
        CheckQueue();
    }
}

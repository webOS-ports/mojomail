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

#include "commands/FolderSyncCommand.h"
#include "EasClient.h"
#include "wbxml/WbxmlEncoder.h"
#include "wbxml/WbxmlParser.h"
#include "wbxml/EasTagCode.h"
#include "data/EasFolder.h"
#include "data/DatabaseInterface.h"

/**
 * Response handler for parsing FolderSync WBXML response
 */
class FolderSyncCommand::ResponseHandler : public WbxmlContentHandler
{
public:
    ResponseHandler(FolderSyncCommand& cmd)
        : m_cmd(cmd)
        , m_inChanges(false)
        , m_inAdd(false)
        , m_inDelete(false)
        , m_inUpdate(false)
    {
    }

    void StartElement(EasTagCode::EasTag tag)
    {
        m_currentTag = tag;

        switch (tag) {
            case EasTagCode::FolderHierarchy_Changes:
                m_inChanges = true;
                break;
            case EasTagCode::FolderHierarchy_Add:
                m_inAdd = true;
                m_currentFolder = EasFolder();
                break;
            case EasTagCode::FolderHierarchy_Delete:
                m_inDelete = true;
                m_deleteServerId.clear();
                break;
            case EasTagCode::FolderHierarchy_Update:
                m_inUpdate = true;
                m_currentFolder = EasFolder();
                break;
            default:
                break;
        }
    }

    void EndElement(EasTagCode::EasTag tag)
    {
        switch (tag) {
            case EasTagCode::FolderHierarchy_Changes:
                m_inChanges = false;
                break;
            case EasTagCode::FolderHierarchy_Add:
                if (m_inAdd) {
                    m_cmd.m_addedFolders.push_back(m_currentFolder);
                }
                m_inAdd = false;
                break;
            case EasTagCode::FolderHierarchy_Delete:
                if (m_inDelete && !m_deleteServerId.empty()) {
                    m_cmd.m_deletedFolders.push_back(m_deleteServerId);
                }
                m_inDelete = false;
                break;
            case EasTagCode::FolderHierarchy_Update:
                if (m_inUpdate) {
                    m_cmd.m_updatedFolders.push_back(m_currentFolder);
                }
                m_inUpdate = false;
                break;
            default:
                break;
        }
        m_currentTag = 0;
    }

    void Text(const std::string& text)
    {
        switch (m_currentTag) {
            case EasTagCode::FolderHierarchy_Status:
                m_cmd.m_status = atoi(text.c_str());
                break;
            case EasTagCode::FolderHierarchy_SyncKey:
                m_cmd.m_syncKey = text;
                break;
            case EasTagCode::FolderHierarchy_ServerId:
                if (m_inAdd || m_inUpdate) {
                    m_currentFolder.SetServerId(text);
                } else if (m_inDelete) {
                    m_deleteServerId = text;
                }
                break;
            case EasTagCode::FolderHierarchy_ParentId:
                m_currentFolder.SetParentId(text);
                break;
            case EasTagCode::FolderHierarchy_DisplayName:
                m_currentFolder.SetDisplayName(text);
                break;
            case EasTagCode::FolderHierarchy_Type:
                m_currentFolder.SetType(static_cast<EasFolderType::Type>(atoi(text.c_str())));
                // Favorite the Inbox by default so it shows in the Email app's
                // unified/favorites view, matching imap/pop.
                if (m_currentFolder.GetType() == EasFolderType::DefaultInbox) {
                    m_currentFolder.SetFavorite(true);
                }
                break;
            default:
                break;
        }
    }

    void OpaqueData(const std::vector<unsigned char>& data)
    {
        // FolderSync doesn't use opaque data
        (void)data;
    }

private:
    FolderSyncCommand&      m_cmd;
    EasTagCode::EasTag      m_currentTag;
    bool                    m_inChanges;
    bool                    m_inAdd;
    bool                    m_inDelete;
    bool                    m_inUpdate;
    EasFolder               m_currentFolder;
    std::string             m_deleteServerId;
};

FolderSyncCommand::FolderSyncCommand(EasClient& client)
    : EasNetworkCommand(client, EasCommandType::FolderSync)
    , m_status(0)
    , m_deferNotify(false)
    , m_existingFolderIdsResolved(false)
    , m_retriedInvalidKey(false)
    , m_saveFoldersSlot(this, &FolderSyncCommand::SaveFoldersResponse)
    , m_deleteFoldersSlot(this, &FolderSyncCommand::DeleteFoldersResponse)
    , m_getFoldersSlot(this, &FolderSyncCommand::GetFoldersResponse)
{
    // Get current sync key from client's account
    if (client.GetAccount()) {
        m_syncKey = client.GetAccount()->GetFolderSyncKey();
    }
    if (m_syncKey.empty()) {
        m_syncKey = "0";  // Initial sync
    }
}

FolderSyncCommand::~FolderSyncCommand()
{
}

void FolderSyncCommand::Run()
{
    MojLogInfo(s_log, "Running FolderSync with syncKey: %s", m_syncKey.c_str());

    // Generate request WBXML
    WbxmlEncoder encoder;
    GenerateRequest(encoder);

    // Send the request
    std::vector<unsigned char> wbxml = encoder.GetWbxml();
    SendRequest(wbxml);
}

void FolderSyncCommand::GenerateRequest(WbxmlEncoder& encoder)
{
    // FolderSync request:
    // <FolderSync>
    //   <SyncKey>0</SyncKey>
    // </FolderSync>

    encoder.StartTag(EasTagCode::FolderHierarchy_FolderSync);
    encoder.Text(EasTagCode::FolderHierarchy_SyncKey, m_syncKey);
    encoder.EndTag(EasTagCode::FolderHierarchy_FolderSync);
}

void FolderSyncCommand::HandleHttpResponse(int statusCode,
                                           const std::vector<unsigned char>& body)
{
    if (statusCode != 200) {
        // Reuse the base class's 401/449/generic-error handling.
        EasNetworkCommand::HandleHttpResponse(statusCode, body);
        return;
    }

    if (body.empty()) {
        Failure(MailError::INTERNAL_ERROR, "Empty FolderSync response");
        return;
    }

    ResponseHandler handler(*this);
    WbxmlParser parser(handler);

    if (!parser.HandleInput(reinterpret_cast<const char*>(body.data()),
                            static_cast<unsigned int>(body.size()))) {
        Failure(MailError::INTERNAL_ERROR, "Failed to parse FolderSync response");
        return;
    }

    ProcessResponse(parser);
}

void FolderSyncCommand::ProcessResponse(WbxmlParser& parser)
{
    // Response is already parsed via ResponseHandler
    // Now process the results

    MojLogInfo(s_log, "FolderSync response: status=%d, syncKey=%s, added=%zu, deleted=%zu, updated=%zu",
               m_status, m_syncKey.c_str(),
               m_addedFolders.size(), m_deletedFolders.size(), m_updatedFolders.size());

    if (m_status == 1) {
        // Success
        SaveFoldersToDatabase();
    } else if (m_status == 9 && !m_retriedInvalidKey) {
        // Invalid sync key: ask for the whole list again, from key 0, once. (The
        // key was reset here before and nothing was sent, so the command never
        // ended: it kept its slot in the CommandManager and the client waited
        // in FolderSyncing for good.) A server that refuses key 0 as well fails
        // the command below; the retry is not repeated.
        MojLogWarning(s_log, "FolderSync invalid sync key, starting again from 0");
        m_retriedInvalidKey = true;
        m_syncKey = "0";
        m_status = 0;
        m_addedFolders.clear();
        m_updatedFolders.clear();
        m_deletedFolders.clear();
        GetClient().FolderSyncKeyInvalid();
        Run();
    } else {
        // Error
        MojLogError(s_log, "FolderSync failed with status %d", m_status);
        Failure(MailError::INTERNAL_ERROR, "FolderSync failed");
    }
}

void FolderSyncCommand::SaveFoldersToDatabase()
{
    MojLogInfo(s_log, "Saving folders to database: %zu added, %zu updated, %zu deleted",
               m_addedFolders.size(), m_updatedFolders.size(), m_deletedFolders.size());

    DatabaseInterface* db = GetClient().GetDatabaseInterface().get();
    if (db) {
        // Dedup: before the first save, fetch this account's existing folders so a
        // re-prime (every folder arrives as an <Add> with no _id) stamps the stored
        // _id onto each and updates in place, instead of creating a second row for
        // every folder. Without this, each FolderSync-from-0 doubles the folder list.
        // Resolved once; GetFoldersResponse fills the map and re-enters here.
        if (!m_existingFolderIdsResolved &&
            (!m_addedFolders.empty() || !m_updatedFolders.empty())) {
            MojErr err = db->GetFolders(m_getFoldersSlot, GetClient().GetAccountId());
            if (err != MojErrNone) {
                MojLogError(s_log, "GetFolders (dedup) failed to issue request: %d", (int)err);
                m_existingFolderIdsResolved = true;  // fall through; dedup skipped
            } else {
                return;  // resume in GetFoldersResponse()
            }
        }

        // Added + updated folders both go through the same put() upsert. A folder
        // whose serverId already exists gets the stored _id stamped on (below) so
        // put updates it in place; a genuinely new folder has no _id and is created.
        std::vector<MojObject> upserts;
        upserts.reserve(m_addedFolders.size() + m_updatedFolders.size());
        for (size_t i = 0; i < m_addedFolders.size(); ++i) {
            MojLogInfo(s_log, "  Add folder: %s (%s) type=%d",
                       m_addedFolders[i].GetDisplayName().c_str(),
                       m_addedFolders[i].GetServerId().c_str(),
                       static_cast<int>(m_addedFolders[i].GetType()));
            MojObject dbObj;
            m_addedFolders[i].ToDatabase(dbObj);
            dbObj.put("accountId", GetClient().GetAccountId());
            // Reuse the existing row's _id if this serverId is already stored, so the
            // re-added folder updates in place (and the in-memory folder carries the
            // real _id for item folderIds via SaveFoldersResponse).
            MojObject existingId;
            if (!dbObj.get("_id", existingId)) {
                std::map<std::string, MojObject>::const_iterator it =
                    m_existingFolderIds.find(m_addedFolders[i].GetServerId());
                if (it != m_existingFolderIds.end()) {
                    dbObj.put("_id", it->second);
                    m_addedFolders[i].SetId(it->second);
                }
            }
            upserts.push_back(dbObj);
        }
        for (size_t i = 0; i < m_updatedFolders.size(); ++i) {
            MojLogInfo(s_log, "  Update folder: %s (%s)",
                       m_updatedFolders[i].GetDisplayName().c_str(),
                       m_updatedFolders[i].GetServerId().c_str());
            MojObject dbObj;
            m_updatedFolders[i].ToDatabase(dbObj);
            dbObj.put("accountId", GetClient().GetAccountId());
            MojObject existingId;
            if (!dbObj.get("_id", existingId)) {
                std::map<std::string, MojObject>::const_iterator it =
                    m_existingFolderIds.find(m_updatedFolders[i].GetServerId());
                if (it != m_existingFolderIds.end()) {
                    dbObj.put("_id", it->second);
                }
            }
            upserts.push_back(dbObj);
        }
        if (!upserts.empty()) {
            MojErr err = db->SaveFolders(m_saveFoldersSlot, upserts);
            if (err != MojErrNone) {
                MojLogError(s_log, "SaveFolders failed to issue request: %d", (int)err);
            } else {
                // The assigned db8 _ids come back in SaveFoldersResponse(); defer
                // notifying the client until then so the in-memory folders carry
                // their _id (emails synced into a folder need it as folderId).
                m_deferNotify = true;
            }
        }

        // Deletes: one request per deleted folder's serverId. Folder deletes are
        // rare (hierarchy changes), so unlike SyncCommand's item deletes this
        // doesn't need a batch/array-query — just reuses one slot sequentially.
        // MojSignal::Slot only tracks the LAST connected request, so if more than
        // one delete lands in the same FolderSync response only the final one's
        // completion gets logged — acceptable since these are fire-and-forget.
        for (size_t i = 0; i < m_deletedFolders.size(); ++i) {
            MojLogInfo(s_log, "  Delete folder: %s", m_deletedFolders[i].c_str());
            MojErr err = db->DeleteFolderByServerId(m_deleteFoldersSlot, GetClient().GetAccountId(),
                                                    m_deletedFolders[i]);
            if (err != MojErrNone) {
                MojLogError(s_log, "DeleteFolderByServerId failed to issue request: %d", (int)err);
            }
        }
    }

    // If no save request is pending, notify + complete now. Otherwise
    // SaveFoldersResponse() does it once the assigned _ids are known.
    if (!m_deferNotify) {
        GetClient().FolderSyncSuccess(m_syncKey, m_addedFolders);
        Complete();
    }
}

MojErr FolderSyncCommand::SaveFoldersResponse(MojObject& response, MojErr errCode)
{
    if (errCode != MojErrNone) {
        MojLogError(s_log, "SaveFolders failed: %d", (int)errCode);
    } else {
        MojLogDebug(s_log, "Folders saved to database");
        // db8 put returns results[] in the same order as the upserts we sent
        // (added folders first, then updated). Copy the assigned _ids back onto
        // the added folders so items synced into them get the correct folderId.
        MojObject results;
        if (response.get("results", results)) {
            for (size_t i = 0; i < m_addedFolders.size(); ++i) {
                MojObject result;
                if (!results.at(i, result)) {
                    break;
                }
                MojObject id;
                if (result.get("id", id)) {
                    m_addedFolders[i].SetId(id);
                }
            }
        }
    }

    // Notify the client now that the folders carry their assigned _ids.
    GetClient().FolderSyncSuccess(m_syncKey, m_addedFolders);
    Complete();
    return MojErrNone;
}

MojErr FolderSyncCommand::DeleteFoldersResponse(MojObject& response, MojErr errCode)
{
    (void)response;
    if (errCode != MojErrNone) {
        MojLogError(s_log, "DeleteFolderByServerId failed: %d", (int)errCode);
    } else {
        MojLogDebug(s_log, "Folder(s) deleted from database");
    }
    return MojErrNone;
}

// Dedup lookup result: map each existing folder's serverId -> _id, then re-enter the
// save so re-added folders update in place instead of duplicating.
MojErr FolderSyncCommand::GetFoldersResponse(MojObject& response, MojErr errCode)
{
    if (errCode != MojErrNone) {
        MojLogError(s_log, "GetFolders (dedup) failed: %d", (int)errCode);
    } else {
        MojObject results;
        if (response.get("results", results)) {
            for (MojObject::ConstArrayIterator it = results.arrayBegin();
                 it != results.arrayEnd(); ++it) {
                MojObject id;
                MojString serverId;
                bool haveSid = false;
                if (it->get("_id", id) &&
                    it->get("serverId", serverId, haveSid) == MojErrNone && haveSid) {
                    m_existingFolderIds[std::string(serverId.data())] = id;
                }
            }
            MojLogInfo(s_log, "Folder dedup: %zu existing folders mapped by serverId",
                       m_existingFolderIds.size());
        }
    }

    m_existingFolderIdsResolved = true;
    SaveFoldersToDatabase();
    return MojErrNone;
}

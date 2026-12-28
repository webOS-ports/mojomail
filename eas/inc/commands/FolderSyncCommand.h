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

#ifndef FOLDERSYNCCOMMAND_H_
#define FOLDERSYNCCOMMAND_H_

#include "commands/EasCommand.h"
#include "data/EasFolder.h"
#include "db/MojDbClient.h"
#include <vector>
#include <string>
#include <map>

/**
 * FolderSyncCommand - Synchronize folder hierarchy
 *
 * Retrieves the list of folders from the Exchange server and
 * updates the local database. This must be run before any
 * collection sync operations.
 *
 * Protocol: [MS-ASCMD] Section 2.2.1.5
 */
class FolderSyncCommand : public EasNetworkCommand
{
public:
    FolderSyncCommand(EasClient& client);
    virtual ~FolderSyncCommand();

    virtual void Run();

protected:
    virtual void GenerateRequest(class WbxmlEncoder& encoder);
    virtual void ProcessResponse(class WbxmlParser& parser);
    virtual void HandleHttpResponse(int statusCode,
                                    const std::vector<unsigned char>& body);

private:
    // Response parsing state
    class ResponseHandler;

    void SaveFoldersToDatabase();
    MojErr SaveFoldersResponse(MojObject& response, MojErr errCode);
    MojErr DeleteFoldersResponse(MojObject& response, MojErr errCode);

    // Dedup: before saving, look up this account's existing folders by serverId so a
    // re-prime (FolderSync from syncKey 0 / after a Status-12 reset) stamps the
    // existing _id onto each re-added folder and updates in place, instead of blind-
    // creating a second row for every folder. GetFoldersResponse fills
    // m_existingFolderIds and re-enters SaveFoldersToDatabase.
    MojErr GetFoldersResponse(MojObject& response, MojErr errCode);

    std::string                 m_syncKey;
    std::vector<EasFolder>      m_addedFolders;
    std::vector<std::string>    m_deletedFolders;
    std::vector<EasFolder>      m_updatedFolders;
    int                         m_status;
    bool                        m_deferNotify;  // wait for save response before notifying client
    bool                        m_existingFolderIdsResolved;
    // Status 9 (invalid sync key) was answered with a second request from key
    // 0 already; it is not answered so again.
    bool                        m_retriedInvalidKey;
    std::map<std::string, MojObject>  m_existingFolderIds;  // serverId -> _id

    MojDbClient::Signal::Slot<FolderSyncCommand>  m_saveFoldersSlot;
    MojDbClient::Signal::Slot<FolderSyncCommand>  m_deleteFoldersSlot;
    MojDbClient::Signal::Slot<FolderSyncCommand>  m_getFoldersSlot;
};

#endif /* FOLDERSYNCCOMMAND_H_ */

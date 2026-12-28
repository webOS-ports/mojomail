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

#ifndef GALSEARCHCOMMAND_H_
#define GALSEARCHCOMMAND_H_

#include "commands/EasCommand.h"
#include "core/MojObject.h"
#include "core/MojServiceMessage.h"
#include <string>
#include <vector>

/**
 * GalSearchCommand - Search the Global Address List (GAL)
 *
 * Runs an EAS Search against the "GAL" store and returns the matching directory
 * contacts to the caller of the searchGal bus method. This is the request/response
 * lookup the webOS Email/Contacts apps use for server-side address completion;
 * it is a one-shot query, not a collection sync, so nothing is written to db8 —
 * the result is replied straight back to the bus message this command carries.
 *
 * Protocol: [MS-ASCMD] Section 2.2.1.17 (Search), GAL namespace [MS-ASCNTC].
 *
 * Request WBXML:
 *   <Search xmlns="Search">
 *     <Store>
 *       <Name>GAL</Name>
 *       <Query>bob</Query>
 *       <Options><Range>0-99</Range></Options>
 *     </Store>
 *   </Search>
 *
 * Response WBXML:
 *   <Search>
 *     <Status>1</Status>
 *     <Response>
 *       <Store>
 *         <Status>1</Status>
 *         <Result>
 *           <Properties>
 *             <gal:DisplayName/><gal:EmailAddress/><gal:FirstName/>...
 *           </Properties>
 *         </Result>
 *         <Range>0-2</Range>
 *         <Total>3</Total>
 *       </Store>
 *     </Response>
 *   </Search>
 */
class GalSearchCommand : public EasNetworkCommand
{
public:
    GalSearchCommand(EasClient& client,
                     MojServiceMessage* msg,
                     const std::string& query,
                     int limit);
    virtual ~GalSearchCommand();

    virtual void Run();

protected:
    virtual void HandleHttpResponse(int statusCode,
                                    const std::vector<unsigned char>& body);
    virtual void Failure(MailError::ErrorCode error, const std::string& message);

    static MojLogger s_log;

private:
    class ResponseHandler;

    // A single GAL directory entry. Only the subset of GAL-namespace fields the
    // webOS address picker needs is captured; empty members are simply omitted
    // from the bus reply (matching the original EasGalContactAdapter::PutString,
    // which skipped empty strings).
    struct GalContact {
        std::string displayName;
        std::string emailAddress;
        std::string firstName;
        std::string lastName;
        std::string company;
        std::string title;
        std::string office;
        std::string alias;
        std::string phone;         // business/work phone (gal:Phone)
        std::string homePhone;
        std::string mobilePhone;
    };

    void GenerateSearchRequest(class WbxmlEncoder& encoder);

    // Reply helpers — exactly one fires per command (guarded by m_replied).
    void SendResults();
    void ReplyError(MailError::ErrorCode error, const std::string& message);

    MojRefCountedPtr<MojServiceMessage>  m_msg;
    std::string                 m_query;
    int                         m_limit;

    // Response state
    int                         m_status;       // Search > Status
    int                         m_storeStatus;  // Search > Response > Store > Status
    int                         m_total;        // ... > Store > Total
    bool                        m_replied;
    std::vector<GalContact>     m_results;
};

#endif /* GALSEARCHCOMMAND_H_ */

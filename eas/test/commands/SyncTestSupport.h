// @@@LICENSE
//
//      Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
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

#ifndef SYNCTESTSUPPORT_H_
#define SYNCTESTSUPPORT_H_

// What the SyncCommand tests share: a SyncCommand whose requests stay here
// instead of going to curl, a reader for the WBXML it sends, a writer for the
// replies a server gives, and the fixture that ties them to a FakeEasDatabase.

#include "client/MockEasClient.h"
#include "commands/SyncCommand.h"
#include "data/FakeEasDatabase.h"
#include "wbxml/EasTagCode.h"
#include "wbxml/WbxmlEncoder.h"
#include <boost/shared_ptr.hpp>
#include <functional>
#include <string>
#include <utility>
#include <vector>

// One element of a WBXML document.
struct WbxmlNode
{
	WbxmlNode() : tag(0) {}

	// The first child with this tag, or NULL.
	const WbxmlNode* Child(EasTagCode::EasTag childTag) const;
	// The first element with this tag anywhere below, or NULL.
	const WbxmlNode* Find(EasTagCode::EasTag anyTag) const;
	bool Has(EasTagCode::EasTag anyTag) const { return Find(anyTag) != NULL; }
	// Text of the first element with this tag anywhere below, or "".
	std::string Text(EasTagCode::EasTag anyTag) const;
	// How many elements with this tag there are below.
	size_t Count(EasTagCode::EasTag anyTag) const;

	EasTagCode::EasTag		tag;
	std::string				text;
	std::vector<WbxmlNode>	children;
};

bool ParseWbxml(const std::vector<unsigned char>& wbxml, WbxmlNode& rootOut);

// A Sync request as the command sent it.
struct SyncRequest
{
	SyncRequest() : hasCommands(false), hasConflict(false), hasSupported(false) {}

	// <ApplicationData> of the Add with this ClientId / the Change with this
	// ServerId, or NULL.
	const WbxmlNode* AddData(const std::string& clientId) const;
	const WbxmlNode* ChangeData(const std::string& serverId) const;
	size_t Changes() const { return order.size(); }

	WbxmlNode					root;
	std::string					syncKey;
	std::string					collectionId;
	bool						hasCommands;
	bool						hasConflict;	// <Conflict> in <Options>
	bool						hasSupported;
	std::vector<std::string>	adds;			// ClientIds
	std::vector<std::string>	changes;		// ServerIds
	std::vector<std::string>	deletes;		// ServerIds
	// The commands in wire order: "A", "C" or "D" for each.
	std::string					order;
};

// Writes the body of a Sync reply.
class SyncReply
{
public:
	typedef std::vector<std::pair<EasTagCode::EasTag, std::string> > Fields;
	typedef std::function<void(WbxmlEncoder&)> AppData;

	SyncReply();

	// Collection <Status> (1 unless set) and the new <SyncKey>.
	SyncReply& Status(int status);
	SyncReply& Key(const std::string& syncKey);
	// <Sync><Status>n</Status></Sync>: a request refused before any collection.
	SyncReply& Refuse(int status);
	SyncReply& MoreAvailable();

	// <Responses>: the verdict on a command of ours. No serverId: none given.
	SyncReply& AddResponse(const std::string& clientId, const std::string& serverId, int status = 1);
	SyncReply& ChangeResponse(const std::string& serverId, int status);
	SyncReply& DeleteResponse(const std::string& serverId, int status);

	// <Commands>: what changed on the server.
	SyncReply& Add(const std::string& serverId, const Fields& fields);
	SyncReply& Add(const std::string& serverId, const AppData& data);
	SyncReply& Change(const std::string& serverId, const Fields& fields);
	SyncReply& Delete(const std::string& serverId);

	std::vector<unsigned char> Wbxml() const;

private:
	struct Item
	{
		char		kind;	// 'A', 'C', 'D'
		std::string	clientId;
		std::string	serverId;
		int			status;
		AppData		data;
	};

	int					m_status;
	int					m_refuse;
	bool				m_more;
	std::string			m_key;
	std::vector<Item>	m_responses;
	std::vector<Item>	m_commands;
};

SyncReply::Fields Field(EasTagCode::EasTag tag, const std::string& text);
SyncReply::Fields operator+(SyncReply::Fields fields, const SyncReply::Fields& more);

// A SyncCommand that keeps its requests and is answered by the test.
class TestSyncCommand : public SyncCommand
{
public:
	TestSyncCommand(EasClient& client, const MojObject& folderId);

	const std::vector<SyncRequest>& Requests() const { return m_requests; }
	const SyncRequest& Request(size_t n) const;
	const SyncRequest& LastRequest() const;
	// Requests not answered yet (0 or 1: the command sends one at a time).
	bool Waiting() const { return m_answered < m_requests.size(); }

	// Answer the request the command is waiting on.
	void Reply(const SyncReply& reply);
	void ReplyBody(int httpStatus, const std::vector<unsigned char>& body);
	void ReplyHttp(int httpStatus);
	void ReplyTransportError();
	// The transfer comes back the way a cancelled one does: stopped by the
	// progress callback, with no answer.
	void ReplyAborted();

	bool Failed() const { return m_failures > 0; }
	int Failures() const { return m_failures; }
	const std::string& FailureText() const { return m_failureText; }
	MailError::ErrorCode FailureCode() const { return m_failureCode; }

	virtual void Failure(MailError::ErrorCode error, const std::string& message);

protected:
	// The seam: what would have been POSTed.
	virtual void SendRequest(const std::vector<unsigned char>& body, const std::string& contentType);

private:
	void Answering();

	std::vector<SyncRequest>	m_requests;
	size_t						m_answered;
	int							m_failures;
	MailError::ErrorCode		m_failureCode;
	std::string					m_failureText;
};

typedef MojRefCountedPtr<TestSyncCommand> TestSyncCommandPtr;

// What a server answers to the n-th (0-based) request of a command.
typedef std::function<SyncReply(const SyncRequest& request, size_t n)> SyncServer;

// A server that accepts everything: Status 1, a new key "K<n>" counting on
// from the request's, and ServerId "srv-<ClientId>" for each Add.
SyncReply AcceptAll(const SyncRequest& request, size_t n);

extern const char* const kEventKind;
extern const char* const kContactKind;
extern const char* const kTaskKind;
extern const char* const kEmailKind;
extern const char* const kFolderKind;

// An account with one folder of a class, its database and its client.
class SyncFixture
{
public:
	// collectionClass: "Calendar", "Contacts", "Tasks" or "Email".
	explicit SyncFixture(const std::string& collectionClass, const char* protocolVersion = "16.1");
	~SyncFixture();

	// The folder record, of the class's default folder type unless given. With
	// a watermark the folder uploads; lastUpsyncRev < 0 leaves it without one.
	// Also makes the folder known to the client.
	void AddFolder(MojInt64 lastUpsyncRev, int type = 0);
	// The account's calendar / task list record, which scopes the rows an app
	// creates. Contacts are scoped by the account and need none.
	void AddContainer();
	// A row as the app writes it: no serverId, no folderId. Returns its _id.
	MojObject AddLocal(const std::string& title);
	// A row that came from the server: with a serverId, in this folder.
	MojObject AddSynced(const std::string& title, const std::string& serverId);
	// The user's edit of a row's title.
	void Retitle(const MojObject& id, const std::string& title);
	// Everything so far is uploaded: move the folder's watermark to now.
	void MarkUploaded();

	const char* Kind() const;
	const char* RevProp() const;
	// The element a row's title goes out in.
	EasTagCode::EasTag TitleTag() const;
	// The property of a stored row its title is in, as a string.
	std::string Title(const MojObject& id) const;
	std::vector<MojObject> LiveRows() const { return db->Rows(Kind()); }
	MojInt64 Watermark() const { return db->Int(folderId, "lastUpsyncRev"); }

	TestSyncCommandPtr NewCommand(const std::string& syncKey);
	// Run the command up to its first request.
	void Start(const TestSyncCommandPtr& command);
	// Answer every request of the command from server until it has none left
	// and the database is idle. With slowDatabase a reply from the server is
	// always delivered before the database answers anything it has queued.
	void Drive(const TestSyncCommandPtr& command, const SyncServer& server,
			   bool slowDatabase = false);
	// Start() and Drive() with a new command; returns it.
	TestSyncCommandPtr Sync(const std::string& syncKey, const SyncServer& server = AcceptAll,
							bool slowDatabase = false);

	std::string							cls;
	MojObject							accountId;
	MojObject							folderId;
	MojObject							containerId;
	std::string							folderServerId;
	boost::shared_ptr<FakeEasDatabase>	db;
	MojRefCountedPtr<MockEasClient>		client;
};

#endif /* SYNCTESTSUPPORT_H_ */

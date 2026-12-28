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

#include "commands/SyncTestSupport.h"
#include <gtest/gtest.h>
#include "client/CommandManager.h"
#include "data/EasFolder.h"
#include "wbxml/WbxmlParser.h"
#include <cstdio>
#include <cstdlib>

const char* const kEventKind = "com.palm.calendarevent.eas:1";
const char* const kContactKind = "com.palm.contact.eas:1";
const char* const kTaskKind = "com.palm.task.eas:1";
const char* const kEmailKind = "com.palm.email.eas:1";
const char* const kFolderKind = "com.palm.folder.eas:1";

namespace {

const char* const kCollectionId = "5";

MojObject Str(const std::string& s)
{
	MojString str;
	(void) str.assign(s.c_str());
	return MojObject(str);
}

// Builds the tree of a document from the parser's events.
class TreeBuilder : public WbxmlContentHandler
{
public:
	explicit TreeBuilder(WbxmlNode& root) : m_root(root), m_haveRoot(false) {}

	void StartElement(EasTagCode::EasTag tag)
	{
		WbxmlNode* node = &m_root;
		if (m_haveRoot && !m_open.empty()) {
			m_open.back()->children.push_back(WbxmlNode());
			node = &m_open.back()->children.back();
		}
		m_haveRoot = true;
		node->tag = tag;
		m_open.push_back(node);
	}
	void EndElement(EasTagCode::EasTag)
	{
		if (!m_open.empty()) {
			m_open.pop_back();
		}
	}
	void Text(const std::string& text)
	{
		if (!m_open.empty()) {
			m_open.back()->text = text;
		}
	}
	void OpaqueData(const std::vector<unsigned char>&) {}

private:
	WbxmlNode&				m_root;
	bool					m_haveRoot;
	// Each points into the children of the one before it, which only grow at
	// the innermost open element.
	std::vector<WbxmlNode*>	m_open;
};

const WbxmlNode* CommandData(const WbxmlNode& root, EasTagCode::EasTag command,
							 EasTagCode::EasTag idTag, const std::string& id)
{
	const WbxmlNode* commands = root.Find(EasTagCode::AirSync_Commands);
	if (!commands) {
		return NULL;
	}
	for (size_t i = 0; i < commands->children.size(); ++i) {
		const WbxmlNode& item = commands->children[i];
		const WbxmlNode* itemId = item.Child(idTag);
		if (item.tag == command && itemId && itemId->text == id) {
			return item.Child(EasTagCode::AirSync_ApplicationData);
		}
	}
	return NULL;
}

SyncRequest ReadRequest(const std::vector<unsigned char>& body)
{
	SyncRequest request;
	if (!ParseWbxml(body, request.root) || request.root.tag != EasTagCode::AirSync_Sync) {
		ADD_FAILURE() << "the request is not a WBXML Sync document";
		return request;
	}
	const WbxmlNode* collection = request.root.Find(EasTagCode::AirSync_Collection);
	if (!collection) {
		ADD_FAILURE() << "the request has no Collection";
		return request;
	}
	const WbxmlNode* node = collection->Child(EasTagCode::AirSync_SyncKey);
	request.syncKey = node ? node->text : std::string();
	node = collection->Child(EasTagCode::AirSync_CollectionId);
	request.collectionId = node ? node->text : std::string();
	request.hasSupported = collection->Child(EasTagCode::AirSync_Supported) != NULL;
	node = collection->Child(EasTagCode::AirSync_Options);
	request.hasConflict = node && node->Child(EasTagCode::AirSync_Conflict) != NULL;

	const WbxmlNode* commands = collection->Child(EasTagCode::AirSync_Commands);
	request.hasCommands = commands != NULL;
	for (size_t i = 0; commands && i < commands->children.size(); ++i) {
		const WbxmlNode& item = commands->children[i];
		if (item.tag == EasTagCode::AirSync_Add) {
			request.adds.push_back(item.Text(EasTagCode::AirSync_ClientId));
			request.order += 'A';
		} else if (item.tag == EasTagCode::AirSync_Change) {
			request.changes.push_back(item.Text(EasTagCode::AirSync_ServerId));
			request.order += 'C';
		} else if (item.tag == EasTagCode::AirSync_Delete) {
			request.deletes.push_back(item.Text(EasTagCode::AirSync_ServerId));
			request.order += 'D';
		} else {
			ADD_FAILURE() << "unexpected element in Commands: " << item.tag;
		}
	}
	return request;
}

void WriteFields(const SyncReply::Fields& fields, WbxmlEncoder& encoder)
{
	for (size_t i = 0; i < fields.size(); ++i) {
		encoder.Text(fields[i].first, fields[i].second);
	}
}

}  // namespace

// ---------------------------------------------------------------------------
// WBXML tree
// ---------------------------------------------------------------------------

const WbxmlNode* WbxmlNode::Child(EasTagCode::EasTag childTag) const
{
	for (size_t i = 0; i < children.size(); ++i) {
		if (children[i].tag == childTag) {
			return &children[i];
		}
	}
	return NULL;
}

const WbxmlNode* WbxmlNode::Find(EasTagCode::EasTag anyTag) const
{
	for (size_t i = 0; i < children.size(); ++i) {
		if (children[i].tag == anyTag) {
			return &children[i];
		}
		const WbxmlNode* below = children[i].Find(anyTag);
		if (below) {
			return below;
		}
	}
	return NULL;
}

std::string WbxmlNode::Text(EasTagCode::EasTag anyTag) const
{
	const WbxmlNode* node = Find(anyTag);
	return node ? node->text : std::string();
}

size_t WbxmlNode::Count(EasTagCode::EasTag anyTag) const
{
	size_t count = 0;
	for (size_t i = 0; i < children.size(); ++i) {
		count += (children[i].tag == anyTag ? 1 : 0) + children[i].Count(anyTag);
	}
	return count;
}

bool ParseWbxml(const std::vector<unsigned char>& wbxml, WbxmlNode& rootOut)
{
	rootOut = WbxmlNode();
	TreeBuilder builder(rootOut);
	WbxmlParser parser(builder);
	return parser.HandleInput(reinterpret_cast<const char*>(wbxml.data()),
							  static_cast<unsigned int>(wbxml.size()));
}

const WbxmlNode* SyncRequest::AddData(const std::string& clientId) const
{
	return CommandData(root, EasTagCode::AirSync_Add, EasTagCode::AirSync_ClientId, clientId);
}

const WbxmlNode* SyncRequest::ChangeData(const std::string& serverId) const
{
	return CommandData(root, EasTagCode::AirSync_Change, EasTagCode::AirSync_ServerId, serverId);
}

// ---------------------------------------------------------------------------
// SyncReply
// ---------------------------------------------------------------------------

SyncReply::SyncReply()
: m_status(1), m_refuse(0), m_more(false)
{
}

SyncReply& SyncReply::Status(int status) { m_status = status; return *this; }
SyncReply& SyncReply::Key(const std::string& syncKey) { m_key = syncKey; return *this; }
SyncReply& SyncReply::Refuse(int status) { m_refuse = status; return *this; }
SyncReply& SyncReply::MoreAvailable() { m_more = true; return *this; }

SyncReply& SyncReply::AddResponse(const std::string& clientId, const std::string& serverId, int status)
{
	Item item;
	item.kind = 'A';
	item.clientId = clientId;
	item.serverId = serverId;
	item.status = status;
	m_responses.push_back(item);
	return *this;
}

SyncReply& SyncReply::ChangeResponse(const std::string& serverId, int status)
{
	Item item;
	item.kind = 'C';
	item.serverId = serverId;
	item.status = status;
	m_responses.push_back(item);
	return *this;
}

SyncReply& SyncReply::DeleteResponse(const std::string& serverId, int status)
{
	ChangeResponse(serverId, status);
	m_responses.back().kind = 'D';
	return *this;
}

SyncReply& SyncReply::Add(const std::string& serverId, const AppData& data)
{
	Item item;
	item.kind = 'A';
	item.serverId = serverId;
	item.status = 0;
	item.data = data;
	m_commands.push_back(item);
	return *this;
}

SyncReply& SyncReply::Add(const std::string& serverId, const Fields& fields)
{
	return Add(serverId, [fields](WbxmlEncoder& encoder) { WriteFields(fields, encoder); });
}

SyncReply& SyncReply::Change(const std::string& serverId, const Fields& fields)
{
	Add(serverId, fields);
	m_commands.back().kind = 'C';
	return *this;
}

SyncReply& SyncReply::Delete(const std::string& serverId)
{
	Item item;
	item.kind = 'D';
	item.serverId = serverId;
	item.status = 0;
	m_commands.push_back(item);
	return *this;
}

std::vector<unsigned char> SyncReply::Wbxml() const
{
	WbxmlEncoder encoder;
	encoder.StartTag(EasTagCode::AirSync_Sync);
	if (m_refuse != 0) {
		encoder.TextInt(EasTagCode::AirSync_Status, m_refuse);
		encoder.EndTag(EasTagCode::AirSync_Sync);
		return encoder.GetWbxml();
	}

	encoder.StartTag(EasTagCode::AirSync_Collections);
	encoder.StartTag(EasTagCode::AirSync_Collection);
	if (!m_key.empty()) {
		encoder.Text(EasTagCode::AirSync_SyncKey, m_key);
	}
	encoder.Text(EasTagCode::AirSync_CollectionId, kCollectionId);
	encoder.TextInt(EasTagCode::AirSync_Status, m_status);
	if (m_more) {
		encoder.EmptyTag(EasTagCode::AirSync_MoreAvailable);
	}

	if (!m_commands.empty()) {
		encoder.StartTag(EasTagCode::AirSync_Commands);
		for (size_t i = 0; i < m_commands.size(); ++i) {
			const Item& item = m_commands[i];
			const EasTagCode::EasTag tag = item.kind == 'A' ? EasTagCode::AirSync_Add
										 : item.kind == 'C' ? EasTagCode::AirSync_Change
										 : EasTagCode::AirSync_Delete;
			encoder.StartTag(tag);
			encoder.Text(EasTagCode::AirSync_ServerId, item.serverId);
			if (item.kind != 'D') {
				encoder.StartTag(EasTagCode::AirSync_ApplicationData);
				item.data(encoder);
				encoder.EndTag(EasTagCode::AirSync_ApplicationData);
			}
			encoder.EndTag(tag);
		}
		encoder.EndTag(EasTagCode::AirSync_Commands);
	}

	if (!m_responses.empty()) {
		encoder.StartTag(EasTagCode::AirSync_Responses);
		for (size_t i = 0; i < m_responses.size(); ++i) {
			const Item& item = m_responses[i];
			const EasTagCode::EasTag tag = item.kind == 'A' ? EasTagCode::AirSync_Add
										 : item.kind == 'C' ? EasTagCode::AirSync_Change
										 : EasTagCode::AirSync_Delete;
			encoder.StartTag(tag);
			if (!item.clientId.empty()) {
				encoder.Text(EasTagCode::AirSync_ClientId, item.clientId);
			}
			if (!item.serverId.empty()) {
				encoder.Text(EasTagCode::AirSync_ServerId, item.serverId);
			}
			encoder.TextInt(EasTagCode::AirSync_Status, item.status);
			encoder.EndTag(tag);
		}
		encoder.EndTag(EasTagCode::AirSync_Responses);
	}

	encoder.EndTag(EasTagCode::AirSync_Collection);
	encoder.EndTag(EasTagCode::AirSync_Collections);
	encoder.EndTag(EasTagCode::AirSync_Sync);
	return encoder.GetWbxml();
}

SyncReply::Fields Field(EasTagCode::EasTag tag, const std::string& text)
{
	return SyncReply::Fields(1, std::make_pair(tag, text));
}

SyncReply::Fields operator+(SyncReply::Fields fields, const SyncReply::Fields& more)
{
	fields.insert(fields.end(), more.begin(), more.end());
	return fields;
}

SyncReply AcceptAll(const SyncRequest& request, size_t)
{
	// "K7" -> "K8"; the priming key "0" -> "K1".
	int number = 0;
	if (request.syncKey.size() > 1 && request.syncKey[0] == 'K') {
		number = atoi(request.syncKey.c_str() + 1);
	}
	char key[32];
	snprintf(key, sizeof(key), "K%d", number + 1);

	SyncReply reply;
	reply.Key(key);
	for (size_t i = 0; i < request.adds.size(); ++i) {
		reply.AddResponse(request.adds[i], "srv-" + request.adds[i]);
	}
	return reply;
}

// ---------------------------------------------------------------------------
// TestSyncCommand
// ---------------------------------------------------------------------------

TestSyncCommand::TestSyncCommand(EasClient& client, const MojObject& folderId)
: SyncCommand(client, folderId),
  m_answered(0),
  m_failures(0),
  m_failureCode(MailError::NONE)
{
}

void TestSyncCommand::SendRequest(const std::vector<unsigned char>& body, const std::string& contentType)
{
	EXPECT_EQ("application/vnd.ms-sync.wbxml", contentType);
	EXPECT_FALSE(Waiting()) << "a request was sent while another was unanswered";
	m_requests.push_back(ReadRequest(body));
}

const SyncRequest& TestSyncCommand::Request(size_t n) const
{
	static const SyncRequest none;
	if (n >= m_requests.size()) {
		ADD_FAILURE() << "the command sent no request " << n << " (" << m_requests.size() << " sent)";
		return none;
	}
	return m_requests[n];
}

const SyncRequest& TestSyncCommand::LastRequest() const
{
	return Request(m_requests.empty() ? 0 : m_requests.size() - 1);
}

void TestSyncCommand::Answering()
{
	ASSERT_TRUE(Waiting()) << "the command is not waiting for a reply";
	m_answered = m_requests.size();
}

void TestSyncCommand::Reply(const SyncReply& reply)
{
	ReplyBody(200, reply.Wbxml());
}

void TestSyncCommand::ReplyBody(int httpStatus, const std::vector<unsigned char>& body)
{
	Answering();
	HandleHttpResponse(httpStatus, body);
}

void TestSyncCommand::ReplyHttp(int httpStatus)
{
	ReplyBody(httpStatus, std::vector<unsigned char>());
}

void TestSyncCommand::ReplyTransportError()
{
	Answering();
	// What OnTransferComplete() does with a curl error (CURLE_COULDNT_CONNECT).
	HandleHttpError(7, "Couldn't connect to server");
}

void TestSyncCommand::ReplyAborted()
{
	ASSERT_TRUE(IsTransferAborted()) << "nothing cancelled the transfer";
	Answering();
	OnTransferComplete(CURLE_ABORTED_BY_CALLBACK, 0);
}

void TestSyncCommand::Failure(MailError::ErrorCode error, const std::string& message)
{
	++m_failures;
	m_failureCode = error;
	m_failureText = message;
	SyncCommand::Failure(error, message);
}

// ---------------------------------------------------------------------------
// SyncFixture
// ---------------------------------------------------------------------------

SyncFixture::SyncFixture(const std::string& collectionClass, const char* protocolVersion)
: cls(collectionClass),
  accountId(Str("account-1")),
  folderId(Str("folder-1")),
  folderServerId(kCollectionId),
  db(new FakeEasDatabase()),
  client(new MockEasClient(accountId, db, protocolVersion))
{
	// Past the handshake: a command the client queues itself (the next window
	// after MoreAvailable) then waits in the manager, which starts paused,
	// instead of sending the client for its account.
	client->SetState(EasClient::State_Idle);
}

SyncFixture::~SyncFixture()
{
}

const char* SyncFixture::Kind() const
{
	return cls == "Calendar" ? kEventKind : cls == "Contacts" ? kContactKind
		 : cls == "Tasks" ? kTaskKind : kEmailKind;
}

const char* SyncFixture::RevProp() const
{
	return cls == "Tasks" ? "syncRev" : "upsyncRev";
}

EasTagCode::EasTag SyncFixture::TitleTag() const
{
	// One return each: the tags of two code pages are of different enums.
	if (cls == "Calendar") {
		return EasTagCode::Calendar_Subject;
	}
	if (cls == "Contacts") {
		return EasTagCode::Contacts_FirstName;
	}
	if (cls == "Tasks") {
		return EasTagCode::Tasks_Subject;
	}
	return EasTagCode::Email_Subject;
}

std::string SyncFixture::Title(const MojObject& id) const
{
	MojObject row;
	if (!db->Get(id, row)) {
		return std::string();
	}
	MojString title;
	bool found = false;
	if (cls == "Contacts") {
		MojObject name;
		if (row.get("name", name)) {
			(void) name.get("givenName", title, found);
		}
	} else {
		(void) row.get("subject", title, found);
	}
	return found ? std::string(title.data()) : std::string();
}

void SyncFixture::AddFolder(MojInt64 lastUpsyncRev, int type)
{
	if (type == 0) {
		type = cls == "Calendar" ? EasFolderType::DefaultCalendar
			 : cls == "Contacts" ? EasFolderType::DefaultContacts
			 : cls == "Tasks" ? EasFolderType::DefaultTasks : EasFolderType::DefaultInbox;
	}
	MojObject folder;
	(void) folder.putString("_kind", kFolderKind);
	(void) folder.put("_id", folderId);
	(void) folder.put("accountId", accountId);
	(void) folder.put("serverId", Str(folderServerId));
	(void) folder.putInt("type", type);
	(void) folder.putString("syncKey", "K1");
	if (lastUpsyncRev >= 0) {
		(void) folder.putInt("lastUpsyncRev", lastUpsyncRev);
	}
	if (cls == "Contacts") {
		// Primed with <Supported> already, unless a test says otherwise.
		(void) folder.putBool("supportedSent", true);
	}
	db->Put(folder);

	EasFolder known;
	known.SetId(folderId);
	known.SetServerId(folderServerId);
	known.SetType(static_cast<EasFolderType::Type>(type));
	known.SetSyncKey("K1");
	client->AddFolder(known);
}

void SyncFixture::AddContainer()
{
	if (cls != "Calendar" && cls != "Tasks") {
		return;
	}
	MojObject container;
	(void) container.putString("_kind", cls == "Calendar" ? "com.palm.calendar.eas:1"
													  : "com.palm.tasklist.eas:1");
	(void) container.put("accountId", accountId);
	containerId = db->Put(container);
}

MojObject SyncFixture::AddLocal(const std::string& title)
{
	MojObject row;
	(void) row.putString("_kind", Kind());
	if (cls == "Calendar") {
		(void) row.put("calendarId", containerId);
		(void) row.put("subject", Str(title));
		// 2026-12-28 12:00 to 13:00 UTC
		(void) row.putInt("dtstart", 1798459200000LL);
		(void) row.putInt("dtend", 1798462800000LL);
		(void) row.putBool("allDay", false);
	} else if (cls == "Contacts") {
		MojObject name;
		(void) name.put("givenName", Str(title));
		(void) name.putString("familyName", "Tester");
		(void) row.put("accountId", accountId);
		(void) row.put("name", name);
	} else if (cls == "Tasks") {
		(void) row.put("taskListId", containerId);
		(void) row.put("subject", Str(title));
		(void) row.putInt("priority", 2);
		(void) row.putBool("completed", false);
	} else {
		(void) row.put("subject", Str(title));
	}
	return db->Put(row);
}

MojObject SyncFixture::AddSynced(const std::string& title, const std::string& serverId)
{
	const MojObject id = AddLocal(title);
	MojObject stamp;
	(void) stamp.put("serverId", Str(serverId));
	(void) stamp.put("folderId", folderId);
	(void) stamp.put("accountId", accountId);
	MojString json;
	(void) stamp.toJson(json);
	db->Merge(id, json.data());
	return id;
}

void SyncFixture::Retitle(const MojObject& id, const std::string& title)
{
	MojObject change;
	if (cls == "Contacts") {
		MojObject name;
		(void) name.put("givenName", Str(title));
		(void) name.putString("familyName", "Tester");
		(void) change.put("name", name);
	} else {
		(void) change.put("subject", Str(title));
	}
	MojString json;
	(void) change.toJson(json);
	db->Merge(id, json.data());
}

void SyncFixture::MarkUploaded()
{
	char json[64];
	snprintf(json, sizeof(json), "{\"lastUpsyncRev\":%lld}", static_cast<long long>(db->LastRev()));
	db->Merge(folderId, json);
}

TestSyncCommandPtr SyncFixture::NewCommand(const std::string& syncKey)
{
	TestSyncCommandPtr command(new TestSyncCommand(*client, folderId));
	command->SetFolderServerId(folderServerId);
	command->SetCollectionClass(cls);
	command->SetSyncKey(syncKey);
	return command;
}

void SyncFixture::Start(const TestSyncCommandPtr& command)
{
	client->GetCommandManager().RunCommand(CommandManager::CommandPtr(command.get()));
	db->RunUntilIdle();
}

namespace {
// The longest sync of any test here is well under a hundred requests.
const size_t kMostRequests = 300;
}

void SyncFixture::Drive(const TestSyncCommandPtr& command, const SyncServer& server,
						bool slowDatabase)
{
	for (int step = 0; step < 100000; ++step) {
		if (command->Waiting()) {
			const size_t n = command->Requests().size() - 1;
			if (n >= kMostRequests) {
				// Sending the same thing over and over: stop while the
				// test can still say which one it was.
				ADD_FAILURE() << "the sync is at its " << (n + 1) << "th request";
				return;
			}
			command->Reply(server(command->LastRequest(), n));
			if (!slowDatabase) {
				db->RunUntilIdle();
			}
		} else if (!db->Pump()) {
			return;
		}
	}
	ADD_FAILURE() << "the sync never ends";
}

TestSyncCommandPtr SyncFixture::Sync(const std::string& syncKey, const SyncServer& server,
									 bool slowDatabase)
{
	TestSyncCommandPtr command = NewCommand(syncKey);
	client->GetCommandManager().RunCommand(CommandManager::CommandPtr(command.get()));
	Drive(command, server, slowDatabase);
	return command;
}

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


// The bus methods of com.palm.eas for mail (move, delete, send, meeting
// response, GAL search, attachment download) and for setting an account up
// (validateAccount and the two OAuth steps).
//
// The validateAccount probe, which the dispatcher runs with curl on the
// calling thread, and the attachment Fetch, whose transfers run on a worker
// thread, are pointed at an HTTP server on 127.0.0.1 inside the test
// (LoopbackServer).

#include <gtest/gtest.h>
#include "EasOAuth.h"
#include "dispatcher/LoopbackServer.h"
#include "dispatcher/TestDispatcher.h"
#include "commands/SyncTestSupport.h"
#include "wbxml/WbxmlEncoder.h"
#include <algorithm>
#include <dirent.h>
#include <sys/stat.h>

namespace {

void ExpectRefused(DispatcherFixture& f, const std::string& method, const std::string& payload,
				   const std::string& text)
{
	SCOPED_TRACE(method + " " + payload);
	FakeMessagePtr msg = f.Call(method, payload);
	ASSERT_EQ(1u, msg->Count());
	EXPECT_TRUE(msg->Failed());
	EXPECT_EQ(MojErrInvalidArg, msg->ErrorCode());
	EXPECT_EQ(text, msg->ErrorText());
	// Refused before anything was made for it.
	EXPECT_EQ(0u, f.dispatcher->ClientCount());
}

// The method made one command, named name, that waits in the account's queue
// with the caller's message: the answer comes from the command.
void ExpectQueued(const std::string& method, const std::string& payload, const std::string& name)
{
	SCOPED_TRACE(method + " " + payload);
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call(method, payload);
	EXPECT_EQ(MojErrNone, msg->handlerErr);
	EXPECT_EQ(0u, msg->Count());
	ASSERT_TRUE(f.HasClient());
	EXPECT_EQ(1, f.Client()->Pending());
	EXPECT_EQ(name, f.Client()->NextPending());
	// The client is new: it has gone for its account first.
	EXPECT_EQ(EasClient::State_GettingAccount, f.Client()->GetState());
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
}

} // namespace

// ---------------------------------------------------------------------------
// moveEmail, deleteEmail, sendMail, meetingResponse, searchGal
// ---------------------------------------------------------------------------

TEST(EasDispatcherMailTest, MoveEmailQueuesAMove)
{
	ExpectQueued("moveEmail",
				 "{\"accountId\":\"account-1\",\"emailIds\":[\"email-1\",\"email-2\"],\"destFolderId\":\"folder-2\"}",
				 "MoveItems");
	// One id instead of a list, and the other name of the folder.
	ExpectQueued("moveEmail", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"folderId\":\"folder-2\"}",
				 "MoveItems");
}

TEST(EasDispatcherMailTest, MoveEmailNeedsAFolderAndMail)
{
	DispatcherFixture f;
	ExpectRefused(f, "moveEmail", "{\"accountId\":\"account-1\",\"emailIds\":[\"email-1\"]}", "Missing destFolderId");
	ExpectRefused(f, "moveEmail", "{\"accountId\":\"account-1\",\"destFolderId\":\"folder-2\"}", "Missing emailIds");
	ExpectRefused(f, "moveEmail", "{\"accountId\":\"account-1\",\"destFolderId\":\"folder-2\",\"emailIds\":[]}",
				  "Missing emailIds");
	// A list that is no list is no mail.
	ExpectRefused(f, "moveEmail",
				  "{\"accountId\":\"account-1\",\"destFolderId\":\"folder-2\",\"emailIds\":\"email-1\"}",
				  "Missing emailIds");
	ExpectRefused(f, "moveEmail",
				  "{\"accountId\":\"account-1\",\"destFolderId\":\"folder-2\",\"emailIds\":{\"0\":\"email-1\"}}",
				  "Missing emailIds");
}

TEST(EasDispatcherMailTest, DeleteEmailQueuesADelete)
{
	// The delete goes to the server as a Sync of the folder.
	ExpectQueued("deleteEmail",
				 "{\"accountId\":\"account-1\",\"folderId\":\"folder-1\",\"emailIds\":[\"email-1\"]}", "Sync");
	ExpectQueued("deleteEmail",
				 "{\"accountId\":\"account-1\",\"folderId\":\"folder-1\",\"emailId\":\"email-1\",\"permanent\":true}",
				 "Sync");
}

TEST(EasDispatcherMailTest, DeleteEmailNeedsAFolderAndMail)
{
	DispatcherFixture f;
	ExpectRefused(f, "deleteEmail", "{\"accountId\":\"account-1\",\"emailIds\":[\"email-1\"]}", "Missing folderId");
	ExpectRefused(f, "deleteEmail", "{\"accountId\":\"account-1\",\"folderId\":\"folder-1\"}", "Missing emailIds");
	ExpectRefused(f, "deleteEmail", "{\"accountId\":\"account-1\",\"folderId\":\"folder-1\",\"emailIds\":[]}",
				  "Missing emailIds");
	ExpectRefused(f, "deleteEmail", "{\"accountId\":\"account-1\",\"folderId\":\"folder-1\",\"emailIds\":17}",
				  "Missing emailIds");
}

TEST(EasDispatcherMailTest, SendMailQueuesASendForAStoredOrAnInlineMail)
{
	ExpectQueued("sendMail", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\"}", "SendMail");
	ExpectQueued("sendMail", "{\"accountId\":\"account-1\",\"id\":\"email-1\"}", "SendMail");
	ExpectQueued("sendMail",
				 "{\"accountId\":\"account-1\",\"email\":{\"subject\":\"hello\",\"to\":[{\"addr\":\"a@example.invalid\"}]}}",
				 "SendMail");
	// Both: the mail given inline is the one sent.
	ExpectQueued("sendMail", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"email\":{\"subject\":\"hello\"}}",
				 "SendMail");
}

TEST(EasDispatcherMailTest, SendMailNeedsAMail)
{
	DispatcherFixture f;
	ExpectRefused(f, "sendMail", "{\"accountId\":\"account-1\"}", "Missing emailId or email");
	// An inline mail has to be an object.
	ExpectRefused(f, "sendMail", "{\"accountId\":\"account-1\",\"email\":\"hello\"}", "Missing emailId or email");
	ExpectRefused(f, "sendMail", "{\"accountId\":\"account-1\",\"email\":[{\"subject\":\"hello\"}]}",
				  "Missing emailId or email");
	ExpectRefused(f, "sendMail", "{\"accountId\":\"account-1\",\"email\":null}", "Missing emailId or email");
}

TEST(EasDispatcherMailTest, MeetingResponseQueuesTheAnswer)
{
	ExpectQueued("meetingResponse", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"response\":1}",
				 "MeetingResponse");
	ExpectQueued("meetingResponse", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"response\":2}",
				 "MeetingResponse");
	ExpectQueued("meetingResponse", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"response\":3}",
				 "MeetingResponse");
	ExpectQueued("meetingResponse", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"userResponse\":3}",
				 "MeetingResponse");
}

TEST(EasDispatcherMailTest, MeetingResponseNeedsTheMailAndOneOfTheThreeAnswers)
{
	DispatcherFixture f;
	const std::string range = "response must be 1 (accept), 2 (tentative) or 3 (decline)";
	ExpectRefused(f, "meetingResponse", "{\"accountId\":\"account-1\",\"response\":1}",
				  "Missing emailId (calendarEventId not yet supported)");
	ExpectRefused(f, "meetingResponse", "{\"accountId\":\"account-1\",\"calendarEventId\":\"event-1\",\"response\":1}",
				  "Missing emailId (calendarEventId not yet supported)");
	ExpectRefused(f, "meetingResponse", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\"}", range);
	ExpectRefused(f, "meetingResponse", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"response\":0}", range);
	ExpectRefused(f, "meetingResponse", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"response\":4}", range);
	ExpectRefused(f, "meetingResponse", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"response\":-1}", range);
	ExpectRefused(f, "meetingResponse", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"response\":null}", range);
	ExpectRefused(f, "meetingResponse",
				  "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"response\":\"accept\"}", range);
	ExpectRefused(f, "meetingResponse",
				  "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"response\":99999999999}", range);
}

TEST(EasDispatcherMailTest, SearchGalQueuesASearch)
{
	ExpectQueued("searchGal", "{\"accountId\":\"account-1\",\"query\":\"jo\"}", "Search");
	// Any limit is taken (it is brought into 1..1000 for the server).
	ExpectQueued("searchGal", "{\"accountId\":\"account-1\",\"query\":\"jo\",\"limit\":0}", "Search");
	ExpectQueued("searchGal", "{\"accountId\":\"account-1\",\"query\":\"jo\",\"limit\":100000}", "Search");
	ExpectQueued("searchGal", "{\"accountId\":\"account-1\",\"query\":\"jo\",\"limit\":\"many\"}", "Search");
}

TEST(EasDispatcherMailTest, SearchGalNeedsSomethingToSearchFor)
{
	DispatcherFixture f;
	ExpectRefused(f, "searchGal", "{\"accountId\":\"account-1\"}", "Missing or empty query");
	ExpectRefused(f, "searchGal", "{\"accountId\":\"account-1\",\"query\":\"\"}", "Missing or empty query");
	// Not the text "null", "17" or "{...}".
	ExpectRefused(f, "searchGal", "{\"accountId\":\"account-1\",\"query\":null}", "Missing or empty query");
	ExpectRefused(f, "searchGal", "{\"accountId\":\"account-1\",\"query\":17}", "Missing or empty query");
	ExpectRefused(f, "searchGal", "{\"accountId\":\"account-1\",\"query\":{\"name\":\"jo\"}}",
				  "Missing or empty query");
}

// What the user waits for goes first: a search and a send overtake the moves
// and deletes queued before them.
TEST(EasDispatcherMailTest, SendAndSearchGoAheadOfMovesAndDeletes)
{
	DispatcherFixture f;
	FakeMessagePtr move = f.Call("moveEmail",
		"{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"destFolderId\":\"folder-2\"}");
	FakeMessagePtr del = f.Call("deleteEmail",
		"{\"accountId\":\"account-1\",\"emailId\":\"email-2\",\"folderId\":\"folder-1\"}");
	EXPECT_EQ("MoveItems", f.Client()->NextPending());
	FakeMessagePtr send = f.Call("sendMail", "{\"accountId\":\"account-1\",\"emailId\":\"email-3\"}");
	EXPECT_EQ("SendMail", f.Client()->NextPending());
	FakeMessagePtr meeting = f.Call("meetingResponse",
		"{\"accountId\":\"account-1\",\"emailId\":\"email-4\",\"response\":1}");
	EXPECT_EQ("SendMail", f.Client()->NextPending());

	EXPECT_EQ(4, f.Client()->Pending());
	EXPECT_EQ(1u, f.dispatcher->ClientCount());
	// The account is fetched once for all of them.
	EXPECT_EQ(1u, f.db->CallCount("GetAccount"));
	EXPECT_EQ(0u, move->Count() + del->Count() + send->Count() + meeting->Count());
}

// ---------------------------------------------------------------------------
// downloadAttachment
// ---------------------------------------------------------------------------

namespace {

const char* const kDownload = "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"partId\":\"part-2\"}";

// A mail with a body part and an attachment, as the Sync stores it: the
// attachment's FileReference is in "section".
const char* const kEmailReply =
	"{\"returnValue\":true,\"results\":[{\"_id\":\"email-1\",\"serverId\":\"5:17\",\"parts\":["
	"{\"_id\":\"part-1\",\"type\":\"body\",\"mimeType\":\"text/html\",\"path\":\"/body.html\"},"
	"{\"_id\":\"part-2\",\"type\":\"attachment\",\"mimeType\":\"application/pdf; name=report.pdf\","
	"\"section\":\"5%3a17%3a0\",\"name\":\"report.pdf\"}]}]}";

// The document of the server's answer to ItemOperations Fetch. The data is
// base64 text in <Data>, or, with part, the number of the part of a multipart
// answer that has it. range and total are left out when "".
std::string FetchDocument(const std::string& contentType, const std::string& base64, int fetchStatus,
						  const std::string& range, const std::string& total, const std::string& part)
{
	WbxmlEncoder encoder;
	encoder.StartTag(EasTagCode::ItemOperations_ItemOperations);
	encoder.Text(EasTagCode::ItemOperations_Status, std::string("1"));
	encoder.StartTag(EasTagCode::ItemOperations_Response);
	encoder.StartTag(EasTagCode::ItemOperations_Fetch);
	char status[16];
	snprintf(status, sizeof(status), "%d", fetchStatus);
	encoder.Text(EasTagCode::ItemOperations_Status, std::string(status));
	encoder.Text(EasTagCode::AirSyncBase_FileReference, std::string("5%3a17%3a0"));
	if (fetchStatus == 1) {
		encoder.StartTag(EasTagCode::ItemOperations_Properties);
		if (!range.empty()) {
			encoder.Text(EasTagCode::ItemOperations_Range, range);
		}
		if (!total.empty()) {
			encoder.Text(EasTagCode::ItemOperations_Total, total);
		}
		if (!contentType.empty()) {
			encoder.Text(EasTagCode::AirSyncBase_ContentType, contentType);
		}
		if (!part.empty()) {
			encoder.Text(EasTagCode::ItemOperations_Part, part);
		} else {
			encoder.Text(EasTagCode::ItemOperations_Data, base64);
		}
		encoder.EndTag(EasTagCode::ItemOperations_Properties);
	}
	encoder.EndTag(EasTagCode::ItemOperations_Fetch);
	encoder.EndTag(EasTagCode::ItemOperations_Response);
	encoder.EndTag(EasTagCode::ItemOperations_ItemOperations);
	const std::vector<unsigned char> wbxml = encoder.GetWbxml();
	return std::string(wbxml.begin(), wbxml.end());
}

// The answer in WBXML: the data as base64 text.
std::string FetchReply(const std::string& contentType, const std::string& base64, int fetchStatus = 1,
					   const std::string& range = std::string(), const std::string& total = std::string())
{
	return FetchDocument(contentType, base64, fetchStatus, range, total, "");
}

// The header that makes an answer a multipart one.
const char* const kMultipart = "Content-Type: application/vnd.ms-sync.multipart\r\n";

std::string Int32(size_t value)
{
	std::string out;
	for (int i = 0; i < 4; ++i) {
		out += static_cast<char>((value >> (8 * i)) & 0xFF);
	}
	return out;
}

// A multipart answer: the document, then the bytes as they are.
std::string MultipartReply(const std::string& contentType, const std::string& bytes,
						   const std::string& range, const std::string& total,
						   const std::string& part = "1")
{
	const std::string document = FetchDocument(contentType, "", 1, range, total, part);
	return Int32(2) + Int32(20) + Int32(document.size()) + Int32(20 + document.size()) + Int32(bytes.size())
		+ document + bytes;
}

// The <Range> a request asks for.
std::string RangeAsked(const LoopbackServer::Request& request)
{
	WbxmlNode document;
	if (!ParseWbxml(std::vector<unsigned char>(request.body.begin(), request.body.end()), document)) {
		return "(no WBXML)";
	}
	const WbxmlNode* options = document.Find(EasTagCode::ItemOperations_Options);
	return options ? options->Text(EasTagCode::ItemOperations_Range) : "(no Options)";
}

// The names in a directory, in order.
std::vector<std::string> Files(const std::string& dir)
{
	std::vector<std::string> names;
	DIR* d = opendir(dir.c_str());
	if (d) {
		while (const struct dirent* entry = readdir(d)) {
			const std::string name = entry->d_name;
			if (name != "." && name != "..") {
				names.push_back(name);
			}
		}
		closedir(d);
	}
	std::sort(names.begin(), names.end());
	return names;
}

// "hello attachment"
const char* const kData = "aGVsbG8gYXR0YWNobWVudA==";

bool Exists(const std::string& path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0;
}

// The caller has its last answer: the path, or an error. (A subscriber's
// progress has neither.)
bool Answered(const FakeMessagePtr& msg)
{
	return msg->Count() > 0 && (msg->Failed() || !StrOf(msg->Last(), "path").empty());
}

// A download up to the point where the mail has been read from the database:
// the server is asked next. The transfers run on a worker thread, so what
// follows is waited for.
struct DownloadFixture : public DispatcherFixture
{
	explicit DownloadFixture(const char* payload = kDownload)
	{
		client = WarmClient("account-1", server.Url());
		msg = Call("downloadAttachment", payload);
	}

	// The download is where the test has to do something for it again: it
	// has sent the merge that stores the path, or the caller has its answer.
	bool Done(size_t merges = 1)
	{
		return WaitFor(*this, [&]() { return service.Count("merge") >= merges || Answered(msg); });
	}
	// Give the download its mail and let it run to there.
	void Fetch(const char* reply = kEmailReply)
	{
		service.Reply("get", 0, reply);
		EXPECT_TRUE(Done()) << "the download does not come to an end";
	}
	// The server has been asked this many times.
	bool Asked(size_t requests)
	{
		return WaitFor(*this, [&]() { return server.Requests().size() >= requests; });
	}

	LoopbackServer					server;
	MojRefCountedPtr<TestEasClient>	client;
	FakeMessagePtr					msg;
};

} // namespace

TEST(EasDispatcherAttachmentTest, TheMailIsReadFromTheDatabaseFirst)
{
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call("downloadAttachment", kDownload);
	EXPECT_EQ(MojErrNone, msg->handlerErr);
	EXPECT_EQ(0u, msg->Count());
	ASSERT_EQ(1u, f.service.Requests().size());
	const FakeLunaService::Sent get = f.service.Request("get");
	EXPECT_EQ("com.palm.db", get.service);
	EXPECT_EQ("{\"ids\":[\"email-1\"]}", ToJson(get.payload));
}

TEST(EasDispatcherAttachmentTest, DownloadNeedsTheMailAndThePart)
{
	DispatcherFixture f;
	ExpectRefused(f, "downloadAttachment", "{\"accountId\":\"account-1\",\"partId\":\"part-2\"}", "Missing emailId");
	ExpectRefused(f, "downloadAttachment", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\"}", "Missing partId");
	ExpectRefused(f, "downloadAttachment", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"partId\":\"\"}",
				  "Missing partId");
	EXPECT_TRUE(f.service.Requests().empty());
}

// The attachment arrives, is written under the account's directory, its
// path is stored in the mail's part, and the caller gets the path.
TEST(EasDispatcherAttachmentTest, TheAttachmentIsFetchedWrittenAndItsPathStored)
{
	DownloadFixture f;
	f.server.Answer(200, "Content-Type: application/vnd.ms-sync.wbxml\r\n", FetchReply("image/png", kData));
	f.Fetch();

	// What the server was asked.
	const std::vector<LoopbackServer::Request> asked = f.server.Requests();
	ASSERT_EQ(1u, asked.size());
	EXPECT_EQ("POST", asked[0].method);
	EXPECT_EQ("/Microsoft-Server-ActiveSync?Cmd=ItemOperations&User=user@example.invalid"
			  "&DeviceId=LUNEOSTEST1&DeviceType=LuneOS", asked[0].target);
	EXPECT_EQ("Bearer token-1", asked[0].Header("authorization"));
	EXPECT_EQ("application/vnd.ms-sync.wbxml", asked[0].Header("content-type"));
	EXPECT_EQ("16.1", asked[0].Header("ms-asprotocolversion"));
	EXPECT_EQ("policy-9", asked[0].Header("x-ms-policykey"));
	// The bytes as they are, not as base64, and no more than a range of them.
	EXPECT_EQ("T", asked[0].Header("ms-asacceptmultipart"));
	EXPECT_EQ("0-1048575", RangeAsked(asked[0]));
	WbxmlNode request;
	ASSERT_TRUE(ParseWbxml(std::vector<unsigned char>(asked[0].body.begin(), asked[0].body.end()), request));
	EXPECT_EQ(EasTagCode::ItemOperations_ItemOperations, request.tag);
	EXPECT_EQ("Mailbox", request.Text(EasTagCode::ItemOperations_Store));
	EXPECT_EQ("5%3a17%3a0", request.Text(EasTagCode::AirSyncBase_FileReference));

	// The file: named after the mail's server id and the part, with the
	// extension of the type the server gave.
	const std::string path = f.root + "/account-1/att_5_17_part-2.png";
	EXPECT_EQ("hello attachment", ReadFile(path));
	EXPECT_EQ(std::vector<std::string>(1, "att_5_17_part-2.png"), Files(f.root + "/account-1"));

	// The path goes into the part it belongs to, and into no other.
	EXPECT_EQ(0u, f.msg->Count());
	ASSERT_EQ(1u, f.service.Count("merge"));
	const FakeLunaService::Sent merge = f.service.Request("merge");
	EXPECT_EQ("com.palm.db", merge.service);
	EXPECT_EQ("{\"objects\":[{\"_id\":\"email-1\",\"parts\":["
			  "{\"_id\":\"part-1\",\"mimeType\":\"text/html\",\"path\":\"/body.html\",\"type\":\"body\"},"
			  "{\"_id\":\"part-2\",\"mimeType\":\"application/pdf; name=report.pdf\",\"name\":\"report.pdf\","
			  "\"path\":\"" + path + "\",\"section\":\"5%3a17%3a0\",\"type\":\"attachment\"}]}]}",
			  ToJson(merge.payload));

	f.service.Reply("merge", 0, "{\"returnValue\":true,\"results\":[{\"id\":\"email-1\",\"rev\":9}]}");
	ASSERT_EQ(1u, f.msg->Count());
	EXPECT_EQ("{\"bytesDownloaded\":16,\"path\":\"" + path + "\",\"returnValue\":true,\"totalBytes\":16}",
			  ToJson(f.msg->Last()));
	EXPECT_EQ(0u, f.service.Waiting());
}

// A caller that subscribed is told the size once the data is there, before
// the answer with the path.
TEST(EasDispatcherAttachmentTest, ASubscriberGetsProgressAndThenThePath)
{
	const char* const subscribes[] = { "true", "false" };
	for (int i = 0; i < 2; ++i) {
		SCOPED_TRACE(subscribes[i]);
		DownloadFixture f((std::string("{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"partId\":\"part-2\","
									   "\"subscribe\":") + subscribes[i] + "}").c_str());
		f.server.Answer(200, "", FetchReply("image/png", kData));
		f.Fetch();
		if (i == 0) {
			ASSERT_EQ(1u, f.msg->Count());
			EXPECT_EQ("{\"bytesDownloaded\":16,\"returnValue\":true,\"totalBytes\":16}", ToJson(f.msg->Last()));
		} else {
			EXPECT_EQ(0u, f.msg->Count());
		}
		f.service.Reply("merge", 0, "{\"returnValue\":true}");
		ASSERT_EQ(i == 0 ? 2u : 1u, f.msg->Count());
		EXPECT_EQ(f.root + "/account-1/att_5_17_part-2.png", StrOf(f.msg->Last(), "path"));
	}
}

// The file is there even when its path could not be stored: the caller
// still gets it.
TEST(EasDispatcherAttachmentTest, ThePathIsGivenEvenWhenItCannotBeStored)
{
	for (int how = 0; how < 3; ++how) {
		SCOPED_TRACE(how);
		DownloadFixture f;
		f.server.Answer(200, "", FetchReply("image/png", kData));
		if (how == 1) {
			// The database refuses the merge.
			f.Fetch();
			EXPECT_EQ(0u, f.msg->Count());
			f.service.Reply("merge", 0, "{\"returnValue\":false,\"errorCode\":-3962,\"errorText\":\"db: quota exceeded\"}");
		} else {
			// The merge cannot be made (0) or cannot be sent (2).
			if (how == 0) {
				f.service.FailNextCreate();
			} else {
				f.service.FailNextSend();
			}
			f.Fetch();
			EXPECT_EQ(0u, f.service.Count("merge"));
		}
		ASSERT_EQ(1u, f.msg->Count());
		EXPECT_TRUE(f.msg->Ok());
		const std::string path = f.root + "/account-1/att_5_17_part-2.png";
		EXPECT_EQ(path, StrOf(f.msg->Last(), "path"));
		EXPECT_EQ("hello attachment", ReadFile(path));
	}
}

// What the file is called: the type the server gives decides the extension,
// else the type the mail has for the part; the mail's id stands in for a
// server id; nothing of either can leave the account's directory.
TEST(EasDispatcherAttachmentTest, TheFileNameComesFromTheMailThePartAndTheType)
{
	struct Case
	{
		const char* partMime;	// as the mail has it; NULL for none
		const char* serverMime;	// as the Fetch answers; "" for none
		const char* extension;
	};
	const Case cases[] = {
		{ "application/pdf; name=report.pdf", "", "pdf" },
		{ "application/pdf", "image/jpeg", "jpg" },
		{ "image/jpg", "", "jpg" },
		{ "IMAGE/GIF", "image/gif", "gif" },
		{ "image/bmp", "", "bmp" },
		{ "text/plain; charset=utf-8", "", "txt" },
		{ " text/html ", "", "html" },
		{ "application/vnd.ms-excel", "", "vnd.ms-excel" },
		{ "application/x-../../etc", "", "x-.._.._etc" },
		{ "application/", "", "bin" },
		{ "nonsense", "", "bin" },
		{ "   ", "", "bin" },
		{ NULL, "", "bin" }
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		SCOPED_TRACE(cases[i].partMime ? cases[i].partMime : "(no type)");
		DownloadFixture f;
		f.server.Answer(200, "", FetchReply(cases[i].serverMime, kData));
		MojObject part;
		(void) part.putString("_id", "part-2");
		(void) part.putString("section", "ref");
		if (cases[i].partMime) {
			(void) part.putString("mimeType", cases[i].partMime);
		}
		f.Fetch(("{\"returnValue\":true,\"results\":[{\"_id\":\"email-1\",\"serverId\":\"5:17\","
								   "\"parts\":[" + ToJson(part) + "]}]}").c_str());
		const std::string expected = f.root + "/account-1/att_5_17_part-2." + cases[i].extension;
		EXPECT_TRUE(Exists(expected)) << expected;
		f.service.Reply("merge", 0, "{\"returnValue\":true}");
		EXPECT_EQ(expected, StrOf(f.msg->Last(), "path"));
	}

	// IMAGE/GIF above: only the server's spelling matched. The mail's own,
	// in capitals, is not one of the known types.
	{
		DownloadFixture f;
		f.server.Answer(200, "", FetchReply("", kData));
		f.Fetch("{\"returnValue\":true,\"results\":[{\"_id\":\"email-1\",\"serverId\":\"5:17\","
								  "\"parts\":[{\"_id\":\"part-2\",\"section\":\"ref\",\"mimeType\":\"IMAGE/GIF\"}]}]}");
		EXPECT_TRUE(Exists(f.root + "/account-1/att_5_17_part-2.GIF"));
	}
	// No server id: the mail's database id. A part id with a path in it.
	{
		DownloadFixture f("{\"accountId\":\"account-1\",\"emailId\":\"++Mail/1\",\"partId\":\"../../part\"}");
		f.server.Answer(200, "", FetchReply("image/png", kData));
		f.Fetch("{\"returnValue\":true,\"results\":[{\"_id\":\"++Mail/1\","
								  "\"parts\":[{\"_id\":\"../../part\",\"section\":\"ref\"}]}]}");
		EXPECT_EQ("hello attachment", ReadFile(f.root + "/account-1/att___Mail_1_.._.._part.png"));
	}
	// Neither a server id nor a database id to name it by.
	{
		DownloadFixture f("{\"accountId\":\"account-1\",\"emailId\":\"\",\"partId\":\"part-2\"}");
		f.server.Answer(200, "", FetchReply("image/png", kData));
		f.Fetch("{\"returnValue\":true,\"results\":[{\"parts\":[{\"_id\":\"part-2\",\"section\":\"ref\"}]}]}");
		EXPECT_EQ("hello attachment", ReadFile(f.root + "/account-1/att_att_part-2.png"));
	}
}

// A part id that is a number is taken as its text (the app sends strings).
TEST(EasDispatcherAttachmentTest, APartIdThatIsANumberIsMatchedAsText)
{
	DownloadFixture f("{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"partId\":7}");
	f.server.Answer(200, "", FetchReply("image/png", kData));
	f.Fetch("{\"returnValue\":true,\"results\":[{\"_id\":\"email-1\",\"serverId\":\"9\","
							  "\"parts\":[{\"_id\":\"7\",\"section\":\"ref\"}]}]}");
	EXPECT_EQ("hello attachment", ReadFile(f.root + "/account-1/att_9_7.png"));
}

// Everything that can be wrong with the mail in the database: answered with
// what is wrong, and the server is not asked.
TEST(EasDispatcherAttachmentTest, AMailOrPartThatIsNotThereIsAnError)
{
	struct Case { const char* reply; MojErr code; const char* text; };
	const Case cases[] = {
		{ "{\"returnValue\":false,\"errorCode\":-3961,\"errorText\":\"db: permission denied\"}",
		  static_cast<MojErr>(-3961), "Failed to load email" },
		{ "{\"returnValue\":false}", MojErrUnknown, "Failed to load email" },
		{ "{\"returnValue\":true}", MojErrInternal, "Email not found" },
		{ "{\"returnValue\":true,\"results\":[]}", MojErrInternal, "Email not found" },
		{ "{\"returnValue\":true,\"results\":{}}", MojErrInternal, "Email not found" },
		{ "{\"returnValue\":true,\"results\":[{\"_id\":\"email-1\"}]}", MojErrInternal, "Part not found in email" },
		{ "{\"returnValue\":true,\"results\":[{\"_id\":\"email-1\",\"parts\":[]}]}", MojErrInternal,
		  "Part not found in email" },
		{ "{\"returnValue\":true,\"results\":[{\"_id\":\"email-1\",\"parts\":\"part-2\"}]}", MojErrInternal,
		  "Part not found in email" },
		{ "{\"returnValue\":true,\"results\":[{\"_id\":\"email-1\",\"parts\":[{\"_id\":\"part-1\",\"section\":\"ref\"},"
		  "17,null,{\"section\":\"ref\"}]}]}", MojErrInternal, "Part not found in email" },
		// The body of a mail has no FileReference: there is nothing to fetch.
		{ "{\"returnValue\":true,\"results\":[{\"_id\":\"email-1\",\"parts\":[{\"_id\":\"part-2\"}]}]}",
		  MojErrInternal, "Part has no FileReference to download" },
		{ "{\"returnValue\":true,\"results\":[{\"_id\":\"email-1\",\"parts\":[{\"_id\":\"part-2\",\"section\":\"\"}]}]}",
		  MojErrInternal, "Part has no FileReference to download" }
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		SCOPED_TRACE(cases[i].reply);
		DownloadFixture f;
		f.Fetch(cases[i].reply);
		ASSERT_EQ(1u, f.msg->Count());
		EXPECT_TRUE(f.msg->Failed());
		EXPECT_EQ(cases[i].code, f.msg->ErrorCode());
		EXPECT_EQ(cases[i].text, f.msg->ErrorText());
		EXPECT_TRUE(f.server.Requests().empty());
		EXPECT_EQ(0u, f.service.Count("merge"));
		EXPECT_FALSE(Exists(f.root + "/account-1"));
	}
}

// A client that has not got its account yet has no server and no token.
TEST(EasDispatcherAttachmentTest, AnAccountThatIsNotLoadedCannotDownload)
{
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call("downloadAttachment", kDownload);
	f.service.Reply("get", 0, kEmailReply);
	ASSERT_EQ(1u, msg->Count());
	EXPECT_TRUE(msg->Failed());
	EXPECT_EQ(MojErrInternal, msg->ErrorCode());
	EXPECT_EQ("Account not ready; sync the account first", msg->ErrorText());
	EXPECT_EQ(0u, f.service.Count("merge"));
}

TEST(EasDispatcherAttachmentTest, AFetchTheServerRefusesIsAnError)
{
	struct Case { int http; std::string body; const char* text; };
	const Case cases[] = {
		{ 401, "", "Authentication failed" },
		{ 500, "", "Fetch failed with HTTP 500" },
		{ 449, "", "Fetch failed with HTTP 449" },
		{ 200, "", "Empty Fetch response" },
		{ 200, FetchReply("", "", 6), "Fetch rejected (ItemOperations status 1, Fetch status 6)" },
		{ 200, FetchReply("image/png", ""), "Fetch returned no data" }
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		SCOPED_TRACE(cases[i].text);
		DownloadFixture f;
		f.server.Answer(cases[i].http, "", cases[i].body);
		f.Fetch();
		EXPECT_EQ(1u, f.server.Requests().size());
		ASSERT_EQ(1u, f.msg->Count());
		EXPECT_TRUE(f.msg->Failed());
		EXPECT_EQ(MojErrInternal, f.msg->ErrorCode());
		EXPECT_EQ(cases[i].text, f.msg->ErrorText());
		EXPECT_EQ(0u, f.service.Count("merge"));
		EXPECT_FALSE(Exists(f.root + "/account-1"));
	}
}

TEST(EasDispatcherAttachmentTest, AServerThatIsNotThereIsAnError)
{
	DispatcherFixture f;
	f.WarmClient("account-1", LoopbackServer::ClosedUrl());
	FakeMessagePtr msg = f.Call("downloadAttachment", kDownload);
	f.service.Reply("get", 0, kEmailReply);
	ASSERT_TRUE(WaitFor(f, [&]() { return msg->Count() >= 1; }));
	ASSERT_EQ(1u, msg->Count());
	EXPECT_TRUE(msg->Failed());
	EXPECT_FALSE(msg->ErrorText().empty());
	EXPECT_EQ(0u, f.service.Count("merge"));
}

TEST(EasDispatcherAttachmentTest, AFileThatCannotBeWrittenIsAnError)
{
	DownloadFixture f;
	// A file where the account's directory would be.
	{
		FILE* file = fopen((f.root + "/account-1").c_str(), "wb");
		ASSERT_TRUE(file != NULL);
		fclose(file);
	}
	f.server.Answer(200, "", FetchReply("image/png", kData));
	f.Fetch();
	ASSERT_EQ(1u, f.msg->Count());
	EXPECT_TRUE(f.msg->Failed());
	EXPECT_EQ("Failed to open attachment file for writing", f.msg->ErrorText());
	EXPECT_EQ(0u, f.service.Count("merge"));
}

TEST(EasDispatcherAttachmentTest, WithoutTheBusTheDownloadFailsAtOnce)
{
	for (int how = 0; how < 2; ++how) {
		SCOPED_TRACE(how);
		DispatcherFixture f;
		if (how == 0) {
			f.service.FailNextCreateAfter(0);
		} else {
			f.service.FailNextSendAfter(0);
		}
		FakeMessagePtr msg = f.Call("downloadAttachment", kDownload);
		ASSERT_EQ(1u, msg->Count());
		EXPECT_TRUE(msg->Failed());
		EXPECT_EQ(how == 0 ? "Failed to create db request" : "Failed to issue db get", msg->ErrorText());
		EXPECT_EQ(0u, f.service.Waiting());
	}
}

// Two downloads at once do not get in each other's way.
TEST(EasDispatcherAttachmentTest, TwoDownloadsRunSideBySide)
{
	DownloadFixture f;
	FakeMessagePtr other = f.Call("downloadAttachment",
		"{\"accountId\":\"account-1\",\"emailId\":\"email-2\",\"partId\":\"part-9\"}");
	ASSERT_EQ(2u, f.service.Count("get"));
	f.server.Answer(200, "", FetchReply("text/plain", "c2Vjb25k"));	// "second"
	f.server.Answer(200, "", FetchReply("image/png", kData));

	f.service.Reply("get", 1, "{\"returnValue\":true,\"results\":[{\"_id\":\"email-2\",\"serverId\":\"5:18\","
							  "\"parts\":[{\"_id\":\"part-9\",\"section\":\"ref-9\"}]}]}");
	// One after the other, so that each gets the answer meant for it.
	ASSERT_TRUE(f.Done(1));
	f.service.Reply("get", 0, kEmailReply);
	ASSERT_TRUE(f.Done(2));
	f.service.Reply("merge", 1, "{\"returnValue\":true}");
	f.service.Reply("merge", 0, "{\"returnValue\":true}");

	EXPECT_EQ(f.root + "/account-1/att_5_17_part-2.png", StrOf(f.msg->Last(), "path"));
	EXPECT_EQ(f.root + "/account-1/att_5_18_part-9.txt", StrOf(other->Last(), "path"));
	EXPECT_EQ("second", ReadFile(f.root + "/account-1/att_5_18_part-9.txt"));
	EXPECT_EQ("hello attachment", ReadFile(f.root + "/account-1/att_5_17_part-2.png"));
}

// ---------------------------------------------------------------------------
// downloadAttachment: an attachment comes a range at a time
// ---------------------------------------------------------------------------

namespace {

const char* const kSubscribed =
	"{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"partId\":\"part-2\",\"subscribe\":true}";

std::string Progress(int bytes, int total)
{
	char buf[96];
	snprintf(buf, sizeof(buf), "{\"bytesDownloaded\":%d,\"returnValue\":true,\"totalBytes\":%d}", bytes, total);
	return buf;
}

} // namespace

// A server gives only so much in one answer (Exchange Online refuses a Fetch
// for more than about 8 MB with status 11), so the next range is asked for
// until the total the server gave is there. A subscriber sees it grow.
TEST(EasDispatcherAttachmentTest, AnAttachmentLargerThanARangeIsFetchedARangeAtATime)
{
	DownloadFixture f(kSubscribed);
	f.server.Answer(200, kMultipart, MultipartReply("image/png", "hello ", "0-5", "16"));
	f.server.Answer(200, kMultipart, MultipartReply("image/png", "attach", "6-11", "16"));
	f.server.Answer(200, kMultipart, MultipartReply("image/png", "ment", "12-15", "16"));
	f.Fetch();

	// Each request starts where the bytes so far end.
	const std::vector<LoopbackServer::Request> asked = f.server.Requests();
	ASSERT_EQ(3u, asked.size());
	EXPECT_EQ("0-1048575", RangeAsked(asked[0]));
	EXPECT_EQ("6-1048581", RangeAsked(asked[1]));
	EXPECT_EQ("12-1048587", RangeAsked(asked[2]));
	for (size_t i = 0; i < asked.size(); ++i) {
		EXPECT_EQ("T", asked[i].Header("ms-asacceptmultipart"));
		EXPECT_EQ("Bearer token-1", asked[i].Header("authorization"));
	}

	ASSERT_EQ(3u, f.msg->Count());
	EXPECT_EQ(Progress(6, 16), ToJson(f.msg->Replies()[0]));
	EXPECT_EQ(Progress(12, 16), ToJson(f.msg->Replies()[1]));
	EXPECT_EQ(Progress(16, 16), ToJson(f.msg->Replies()[2]));

	const std::string path = f.root + "/account-1/att_5_17_part-2.png";
	EXPECT_EQ("hello attachment", ReadFile(path));
	EXPECT_EQ(std::vector<std::string>(1, "att_5_17_part-2.png"), Files(f.root + "/account-1"));

	ASSERT_EQ(1u, f.service.Count("merge"));
	f.service.Reply("merge", 0, "{\"returnValue\":true}");
	ASSERT_EQ(4u, f.msg->Count());
	EXPECT_EQ("{\"bytesDownloaded\":16,\"path\":\"" + path + "\",\"returnValue\":true,\"totalBytes\":16}",
			  ToJson(f.msg->Last()));
}

// The part of a multipart answer is the attachment's bytes, whatever they
// are: nothing of it is decoded.
TEST(EasDispatcherAttachmentTest, TheBytesOfAMultipartAnswerAreTakenAsTheyAre)
{
	const std::string bytes("\x00\x01\xff=\r\n\x00+/ aGVsbG8=", 19);
	DownloadFixture f;
	f.server.Answer(200, "content-type:   Application/VND.ms-sync.multipart; charset=x\r\n",
					MultipartReply("application/octet-stream", bytes, "0-18", "19"));
	f.Fetch();
	EXPECT_EQ(1u, f.server.Requests().size());
	EXPECT_EQ(bytes, ReadFile(f.root + "/account-1/att_5_17_part-2.octet-stream"));
}

// A server that does not know MS-ASAcceptMultiPart answers in WBXML, with
// each range as base64.
TEST(EasDispatcherAttachmentTest, RangesThatComeAsBase64AreReadToo)
{
	DownloadFixture f;
	f.server.Answer(200, "Content-Type: application/vnd.ms-sync.wbxml\r\n",
					FetchReply("image/png", "aGVsbG8g", 1, "0-5", "16"));	// "hello "
	f.server.Answer(200, "", FetchReply("image/png", "YXR0YWNobWVudA==", 1, "6-15", "16"));	// "attachment"
	f.Fetch();
	EXPECT_EQ(2u, f.server.Requests().size());
	EXPECT_EQ("hello attachment", ReadFile(f.root + "/account-1/att_5_17_part-2.png"));
}

// A server that gives no total: a range that comes back full is followed by
// the next, one that comes back short was the last.
TEST(EasDispatcherAttachmentTest, WithoutATotalARangeThatIsShortIsTheLast)
{
	DownloadFixture f(kSubscribed);
	const std::string full(1024 * 1024, 'a');
	f.server.Answer(200, kMultipart, MultipartReply("text/plain", full, "0-1048575", ""));
	f.server.Answer(200, kMultipart, MultipartReply("text/plain", "tail", "1048576-1048579", ""));
	f.Fetch();

	const std::vector<LoopbackServer::Request> asked = f.server.Requests();
	ASSERT_EQ(2u, asked.size());
	EXPECT_EQ("1048576-2097151", RangeAsked(asked[1]));
	EXPECT_EQ(full + "tail", ReadFile(f.root + "/account-1/att_5_17_part-2.txt"));
	// Without a total the size is what there is so far.
	ASSERT_EQ(2u, f.msg->Count());
	EXPECT_EQ(Progress(1048576, 1048576), ToJson(f.msg->Replies()[0]));
	EXPECT_EQ(Progress(1048580, 1048580), ToJson(f.msg->Replies()[1]));
}

// While the ranges come the file has a name of its own; the attachment's
// name is given to a file that is complete.
TEST(EasDispatcherAttachmentTest, TheFileHasItsNameOnlyWhenItIsComplete)
{
	DownloadFixture f;
	f.server.Answer(200, kMultipart, MultipartReply("image/png", "hello ", "0-5", "16"));
	f.server.AnswerOnRelease(200, kMultipart, MultipartReply("image/png", "attachment", "6-15", "16"));
	f.service.Reply("get", 0, kEmailReply);
	ASSERT_TRUE(f.Asked(2));

	const std::string dir = f.root + "/account-1";
	const std::vector<std::string> during = Files(dir);
	ASSERT_EQ(1u, during.size());
	EXPECT_EQ(0u, during[0].find("att_5_17_part-2.part.")) << during[0];
	EXPECT_EQ(0u, f.msg->Count());
	EXPECT_EQ(0u, f.service.Count("merge"));

	f.server.Release();
	ASSERT_TRUE(f.Done());
	EXPECT_EQ(std::vector<std::string>(1, "att_5_17_part-2.png"), Files(dir));
	EXPECT_EQ("hello attachment", ReadFile(dir + "/att_5_17_part-2.png"));
	// Readable by the app that shows it, as before it had another name first.
	struct stat st;
	ASSERT_EQ(0, stat((dir + "/att_5_17_part-2.png").c_str(), &st));
	EXPECT_EQ(0644u, static_cast<unsigned>(st.st_mode & 0777));
}

// The transfer is not on the service's own thread: it answers other callers
// while a range is on its way.
TEST(EasDispatcherAttachmentTest, TheServiceGoesOnWhileARangeIsOnItsWay)
{
	DownloadFixture f;
	f.server.AnswerOnRelease(200, kMultipart, MultipartReply("image/png", "hello attachment", "0-15", "16"));
	f.service.Reply("get", 0, kEmailReply);
	ASSERT_TRUE(f.Asked(1));
	EXPECT_EQ(0u, f.msg->Count());

	FakeMessagePtr other = f.Call("downloadAttachment", "{\"accountId\":\"account-1\",\"emailId\":\"email-1\"}");
	ASSERT_EQ(1u, other->Count());
	EXPECT_EQ("Missing partId", other->ErrorText());

	f.server.Release();
	ASSERT_TRUE(f.Done());
	EXPECT_EQ("hello attachment", ReadFile(f.root + "/account-1/att_5_17_part-2.png"));
}

// A download that fails after its first range leaves no file behind, and the
// part gets no path.
TEST(EasDispatcherAttachmentTest, ADownloadThatFailsHalfWayLeavesNothing)
{
	struct Case { int http; const char* headers; std::string body; const char* text; };
	const Case cases[] = {
		{ 500, "", "", "Fetch failed with HTTP 500" },
		{ 200, "", FetchReply("", "", 11), "Fetch rejected (ItemOperations status 1, Fetch status 11)" },
		// Not the bytes that come next.
		{ 200, kMultipart, MultipartReply("image/png", "ttach", "7-11", "16"),
		  "Fetch answered with another range than the one asked for" },
		{ 200, kMultipart, MultipartReply("image/png", "hello ", "0-5", "16"),
		  "Fetch answered with another range than the one asked for" },
		// The whole attachment, as a server that knows no ranges would send
		// it: too late for that.
		{ 200, "", FetchReply("image/png", kData), "Fetch answered with another range than the one asked for" }
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		SCOPED_TRACE(i);
		DownloadFixture f(kSubscribed);
		f.server.Answer(200, kMultipart, MultipartReply("image/png", "hello ", "0-5", "16"));
		f.server.Answer(cases[i].http, cases[i].headers, cases[i].body);
		f.Fetch();
		EXPECT_EQ(2u, f.server.Requests().size());
		ASSERT_EQ(2u, f.msg->Count());
		EXPECT_EQ(Progress(6, 16), ToJson(f.msg->Replies()[0]));
		EXPECT_TRUE(f.msg->Failed());
		EXPECT_EQ(MojErrInternal, f.msg->ErrorCode());
		EXPECT_EQ(cases[i].text, f.msg->ErrorText());
		EXPECT_EQ(0u, f.service.Count("merge"));
		EXPECT_TRUE(Files(f.root + "/account-1").empty());
	}
}

// An account that is disabled or deleted while its attachment comes: the
// range on its way is the last one asked for.
TEST(EasDispatcherAttachmentTest, AnAccountTakenOutOfServiceStopsTheDownload)
{
	{
		DownloadFixture f;
		f.server.Answer(200, kMultipart, MultipartReply("image/png", "hello ", "0-5", "16"));
		f.server.AnswerOnRelease(200, kMultipart, MultipartReply("image/png", "attach", "6-11", "16"));
		f.server.Answer(200, kMultipart, MultipartReply("image/png", "ment", "12-15", "16"));
		f.service.Reply("get", 0, kEmailReply);
		ASSERT_TRUE(f.Asked(2));
		f.client->Disable();
		f.server.Release();
		ASSERT_TRUE(f.Done());
		EXPECT_EQ(2u, f.server.Requests().size());
		ASSERT_EQ(1u, f.msg->Count());
		EXPECT_TRUE(f.msg->Failed());
		EXPECT_EQ("Account is no longer in service", f.msg->ErrorText());
		EXPECT_EQ(0u, f.service.Count("merge"));
		EXPECT_TRUE(Files(f.root + "/account-1").empty());
	}
	// Out of service before the download starts: the server is not asked.
	{
		DownloadFixture f;
		f.client->Disable();
		f.service.Reply("get", 0, kEmailReply);
		ASSERT_EQ(1u, f.msg->Count());
		EXPECT_EQ("Account is no longer in service", f.msg->ErrorText());
		EXPECT_TRUE(f.server.Requests().empty());
		EXPECT_FALSE(Exists(f.root + "/account-1"));
	}
}

// What a server says about its answer is not believed where it does not
// fit: the parts of a multipart answer lie within it, a range, a total and a
// part are numbers, and an attachment has an end.
TEST(EasDispatcherAttachmentTest, AnAnswerThatIsNotWhatItSaysIsRefused)
{
	const std::string document = FetchDocument("image/png", "", 1, "0-15", "16", "1");
	const std::string bytes = "hello attachment";
	const char* const kBadMultipart = "Failed to parse multipart Fetch response";
	const char* const kBadNumber = "Fetch response has a malformed Range, Total or Part";
	const char* const kNoSuchPart = "Fetch response refers to a part it does not have";
	struct Case { const char* headers; std::string body; const char* text; };
	const Case cases[] = {
		// Shorter than the number of its parts.
		{ kMultipart, std::string("\x02\x00\x00", 3), kBadMultipart },
		{ kMultipart, Int32(0) + document, kBadMultipart },
		// More parts than the body has room to list.
		{ kMultipart, Int32(0xFFFFFFFF) + Int32(20) + Int32(document.size()) + document, kBadMultipart },
		{ kMultipart, Int32(3) + Int32(20) + Int32(document.size()) + Int32(20) + Int32(4), kBadMultipart },
		// A part that starts within the list of parts, or beyond the end.
		{ kMultipart, Int32(2) + Int32(4) + Int32(8) + Int32(20 + document.size()) + Int32(bytes.size())
					  + document + bytes, kBadMultipart },
		{ kMultipart, Int32(2) + Int32(20) + Int32(document.size()) + Int32(20 + document.size() + bytes.size() + 1)
					  + Int32(0) + document + bytes, kBadMultipart },
		// A part that is longer than what is left of the body.
		{ kMultipart, Int32(2) + Int32(20) + Int32(document.size()) + Int32(20 + document.size())
					  + Int32(bytes.size() + 1) + document + bytes, kBadMultipart },
		{ kMultipart, Int32(2) + Int32(20) + Int32(document.size()) + Int32(20 + document.size())
					  + Int32(0xFFFFFFF0) + document + bytes, kBadMultipart },
		// No document.
		{ kMultipart, Int32(2) + Int32(20) + Int32(0) + Int32(20) + Int32(bytes.size()) + bytes,
		  "Failed to parse Fetch response" },
		// A part that is not there, or is the document itself, and a part in
		// an answer that has none.
		{ kMultipart, MultipartReply("image/png", bytes, "0-15", "16", "2"), kNoSuchPart },
		{ kMultipart, MultipartReply("image/png", bytes, "0-15", "16", "0"), kBadNumber },
		{ kMultipart, MultipartReply("image/png", bytes, "0-15", "16", "one"), kBadNumber },
		{ kMultipart, MultipartReply("image/png", bytes, "0-15", "16", "65536"), kBadNumber },
		{ "", document, kNoSuchPart },
		// The part is there and empty.
		{ kMultipart, MultipartReply("image/png", "", "0-15", "16"), "Fetch returned no data" },
		// Ranges and totals that are none.
		{ kMultipart, MultipartReply("image/png", bytes, "15", "16"), kBadNumber },
		{ kMultipart, MultipartReply("image/png", bytes, "-", "16"), kBadNumber },
		{ kMultipart, MultipartReply("image/png", bytes, "a-b", "16"), kBadNumber },
		{ kMultipart, MultipartReply("image/png", bytes, "15-0", "16"), kBadNumber },
		{ kMultipart, MultipartReply("image/png", bytes, "0-99999999999999999999", "16"), kBadNumber },
		{ kMultipart, MultipartReply("image/png", bytes, "0-15", "16 bytes"), kBadNumber },
		{ kMultipart, MultipartReply("image/png", bytes, "0-15", "-16"), kBadNumber },
		// More than any attachment is: 150 MB and a byte.
		{ kMultipart, MultipartReply("image/png", bytes, "0-15", "157286401"), "Attachment is too large" }
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		SCOPED_TRACE(i);
		DownloadFixture f;
		f.server.Answer(200, cases[i].headers, cases[i].body);
		f.Fetch();
		EXPECT_EQ(1u, f.server.Requests().size());
		ASSERT_EQ(1u, f.msg->Count());
		EXPECT_TRUE(f.msg->Failed());
		EXPECT_EQ(cases[i].text, f.msg->ErrorText());
		EXPECT_EQ(0u, f.service.Count("merge"));
		EXPECT_FALSE(Exists(f.root + "/account-1"));
	}

	// The largest there is, is taken.
	DownloadFixture f;
	f.server.Answer(200, kMultipart, MultipartReply("image/png", bytes, "0-15", "157286400"));
	f.server.Answer(200, "", FetchReply("", "", 8));
	f.Fetch();
	EXPECT_EQ(2u, f.server.Requests().size());
	EXPECT_EQ("Fetch rejected (ItemOperations status 1, Fetch status 8)", f.msg->ErrorText());
}

// Two downloads of one attachment at once each write a file of their own
// while the ranges come, and both end with the attachment.
TEST(EasDispatcherAttachmentTest, TwoDownloadsOfOneAttachmentDoNotShareAFile)
{
	DownloadFixture f;
	FakeMessagePtr other = f.Call("downloadAttachment", kDownload);
	ASSERT_EQ(2u, f.service.Count("get"));
	// Whichever asks first: the two ask for the same.
	for (int i = 0; i < 2; ++i) {
		f.server.Answer(200, kMultipart, MultipartReply("image/png", "hello ", "0-5", "16"));
	}
	for (int i = 0; i < 2; ++i) {
		f.server.Answer(200, kMultipart, MultipartReply("image/png", "attachment", "6-15", "16"));
	}
	f.service.Reply("get", 0, kEmailReply);
	f.service.Reply("get", 1, kEmailReply);
	ASSERT_TRUE(f.Done(2));
	EXPECT_EQ(4u, f.server.Requests().size());
	EXPECT_EQ(0u, f.msg->Count());
	EXPECT_EQ(0u, other->Count());
	f.service.Reply("merge", 0, "{\"returnValue\":true}");
	f.service.Reply("merge", 1, "{\"returnValue\":true}");

	const std::string path = f.root + "/account-1/att_5_17_part-2.png";
	EXPECT_EQ(path, StrOf(f.msg->Last(), "path"));
	EXPECT_EQ(path, StrOf(other->Last(), "path"));
	EXPECT_EQ("hello attachment", ReadFile(path));
	EXPECT_EQ(std::vector<std::string>(1, "att_5_17_part-2.png"), Files(f.root + "/account-1"));
}

// The file is complete and cannot have the attachment's name.
TEST(EasDispatcherAttachmentTest, AFileThatCannotBeGivenItsNameIsAnError)
{
	DownloadFixture f;
	// A directory where the attachment would be.
	ASSERT_EQ(0, mkdir((f.root + "/account-1").c_str(), 0755));
	ASSERT_EQ(0, mkdir((f.root + "/account-1/att_5_17_part-2.png").c_str(), 0755));
	f.server.Answer(200, kMultipart, MultipartReply("image/png", "hello attachment", "0-15", "16"));
	f.Fetch();
	ASSERT_EQ(1u, f.msg->Count());
	EXPECT_TRUE(f.msg->Failed());
	EXPECT_EQ("Failed to write attachment file", f.msg->ErrorText());
	EXPECT_EQ(0u, f.service.Count("merge"));
	EXPECT_EQ(std::vector<std::string>(1, "att_5_17_part-2.png"), Files(f.root + "/account-1"));
}

// The service's own place for them.
TEST(EasDispatcherAttachmentTest, TheServiceWritesUnderItsBodiesDirectory)
{
	DispatcherFixture f;
	EXPECT_EQ("/var/lib/mojomail-eas/bodies", f.dispatcher->ServiceAttachmentRoot());
}

// ---------------------------------------------------------------------------
// validateAccount
// ---------------------------------------------------------------------------

namespace {

std::string ValidatePayload(const std::string& server, const std::string& rest = "\"accessToken\":\"token-v\"")
{
	return "{\"server\":\"" + server + "\"," + rest + "}";
}

} // namespace

TEST(EasDispatcherValidateTest, WithoutAServerOrATokenThereIsNothingToAsk)
{
	const char* const payloads[] = {
		"{}", "{\"username\":\"jo\",\"password\":\"secret\"}", "{\"server\":\"\",\"username\":\"jo\"}",
		"{\"server\":null,\"accessToken\":null}", "{\"server\":17,\"config\":{\"server\":{}}}",
		"{\"config\":\"none\",\"credentials\":[]}"
	};
	for (size_t i = 0; i < sizeof(payloads) / sizeof(payloads[0]); ++i) {
		SCOPED_TRACE(payloads[i]);
		DispatcherFixture f;
		FakeMessagePtr msg = f.Call("validateAccount", payloads[i]);
		ASSERT_EQ(1u, msg->Count());
		EXPECT_TRUE(msg->Failed());
		EXPECT_EQ(MailError::INTERNAL_ERROR, msg->ErrorCode());
		EXPECT_EQ("No Exchange server configured (autodiscover not yet implemented)", msg->ErrorText());
	}
}

// The probe is an OPTIONS with the account's credentials on the server's
// ActiveSync address.
TEST(EasDispatcherValidateTest, AServerThatAcceptsTheTokenValidates)
{
	DispatcherFixture f;
	LoopbackServer server;
	server.Answer(200, "MS-ASProtocolVersions: 14.1,16.1\r\n");
	FakeMessagePtr msg = f.Call("validateAccount", ValidatePayload(server.Url()));
	EXPECT_EQ("{\"returnValue\":true}", ToJson(msg->Last()));
	EXPECT_EQ(1u, msg->Count());

	const std::vector<LoopbackServer::Request> asked = server.Requests();
	ASSERT_EQ(1u, asked.size());
	EXPECT_EQ("OPTIONS", asked[0].method);
	EXPECT_EQ("/Microsoft-Server-ActiveSync", asked[0].target);
	EXPECT_EQ("Bearer token-v", asked[0].Header("authorization"));
	EXPECT_EQ("webOS-EAS/3.0 (mojomail-legacy-eas)", asked[0].Header("user-agent"));
	// Validating makes no client and stores nothing.
	EXPECT_EQ(0u, f.dispatcher->ClientCount());
	EXPECT_TRUE(f.db->Calls().empty());
}

TEST(EasDispatcherValidateTest, TheServerAddressIsCompletedOnce)
{
	const char* const suffixes[] = { "", "/", "/Microsoft-Server-ActiveSync" };
	for (size_t i = 0; i < 3; ++i) {
		SCOPED_TRACE(suffixes[i]);
		DispatcherFixture f;
		LoopbackServer server;
		server.Answer(200);
		EXPECT_TRUE(f.Call("validateAccount", ValidatePayload(server.Url() + suffixes[i]))->Ok());
		ASSERT_EQ(1u, server.Requests().size());
		EXPECT_EQ("/Microsoft-Server-ActiveSync", server.Requests()[0].target);
	}
}

// The token and the server come in the same shapes accountCreated reads.
TEST(EasDispatcherValidateTest, TheCredentialsAreReadWhereverTheWizardPutThem)
{
	DispatcherFixture f;
	LoopbackServer server;
	server.Answer(200);
	server.Answer(200);
	server.Answer(200);
	EXPECT_TRUE(f.Call("validateAccount",
		"{\"config\":{\"serverUrl\":\"" + server.Url() + "\"},"
		"\"credentials\":{\"common\":{\"accessToken\":\"token-c\",\"refreshToken\":\"r\",\"expiry\":3600}}}")->Ok());
	EXPECT_TRUE(f.Call("validateAccount",
		"{\"hostname\":\"" + server.Url() + "\",\"config\":{\"accessToken\":\"token-d\"}}")->Ok());
	// Wrong types are not there: the string in config is the token.
	EXPECT_TRUE(f.Call("validateAccount",
		"{\"url\":\"" + server.Url() + "\",\"accessToken\":null,\"config\":{\"accessToken\":\"token-e\"}}")->Ok());
	const std::vector<LoopbackServer::Request> asked = server.Requests();
	ASSERT_EQ(3u, asked.size());
	EXPECT_EQ("Bearer token-c", asked[0].Header("authorization"));
	EXPECT_EQ("Bearer token-d", asked[1].Header("authorization"));
	EXPECT_EQ("Bearer token-e", asked[2].Header("authorization"));
}

TEST(EasDispatcherValidateTest, ARejectedLoginIsABadPassword)
{
	const int codes[] = { 401, 403 };
	for (int i = 0; i < 2; ++i) {
		SCOPED_TRACE(codes[i]);
		DispatcherFixture f;
		LoopbackServer server;
		server.Answer(codes[i]);
		FakeMessagePtr msg = f.Call("validateAccount", ValidatePayload(server.Url()));
		ASSERT_EQ(1u, msg->Count());
		EXPECT_TRUE(msg->Failed());
		EXPECT_EQ(MailError::BAD_USERNAME_OR_PASSWORD, msg->ErrorCode());
		EXPECT_EQ("Authentication rejected by the server (HTTP 401). Office 365 requires OAuth2 modern auth.",
				  msg->ErrorText());
	}
}

// With a password and no token the login is offered as Basic or NTLM: the
// first request carries none, and the server's 401 is the answer here.
TEST(EasDispatcherValidateTest, APasswordAccountIsProbedToo)
{
	DispatcherFixture f;
	LoopbackServer server;
	server.Answer(401);
	FakeMessagePtr msg = f.Call("validateAccount",
		ValidatePayload(server.Url(), "\"username\":\"jo\",\"domain\":\"CORP\",\"credentials\":{\"password\":\"secret\"}"));
	EXPECT_TRUE(msg->Failed());
	EXPECT_EQ(MailError::BAD_USERNAME_OR_PASSWORD, msg->ErrorCode());
	ASSERT_EQ(1u, server.Requests().size());
	EXPECT_EQ("OPTIONS", server.Requests()[0].method);
	EXPECT_EQ(0u, server.Requests()[0].headers.count("authorization"));
}

TEST(EasDispatcherValidateTest, AnyOtherAnswerIsReportedWithItsStatus)
{
	const int codes[] = { 500, 404, 302, 204 };
	for (int i = 0; i < 4; ++i) {
		SCOPED_TRACE(codes[i]);
		DispatcherFixture f;
		LoopbackServer server;
		server.Answer(codes[i]);
		FakeMessagePtr msg = f.Call("validateAccount", ValidatePayload(server.Url()));
		ASSERT_EQ(1u, msg->Count());
		EXPECT_TRUE(msg->Failed());
		EXPECT_EQ(MailError::INTERNAL_ERROR, msg->ErrorCode());
		char text[64];
		snprintf(text, sizeof(text), "Unexpected server response: HTTP %d", codes[i]);
		EXPECT_EQ(text, msg->ErrorText());
	}
}

TEST(EasDispatcherValidateTest, AServerThatIsNotThereIsAConnectionFailure)
{
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call("validateAccount", ValidatePayload(LoopbackServer::ClosedUrl()));
	ASSERT_EQ(1u, msg->Count());
	EXPECT_TRUE(msg->Failed());
	EXPECT_EQ(MailError::CONNECTION_FAILED, msg->ErrorCode());
	// curl's words for it.
	EXPECT_FALSE(msg->ErrorText().empty());
	EXPECT_NE("Connection failed", msg->ErrorText());
}

// Office 365 answers 451 with the mailbox's own server in X-MS-Location;
// the probe goes there, once.
TEST(EasDispatcherValidateTest, ARedirectToTheMailboxServerIsFollowedOnce)
{
	{
		DispatcherFixture f;
		LoopbackServer server;
		server.Answer(451, "X-MS-Location:   " + server.Url() + "/regional/Microsoft-Server-ActiveSync  \r\n");
		server.Answer(200);
		FakeMessagePtr msg = f.Call("validateAccount", ValidatePayload(server.Url()));
		EXPECT_TRUE(msg->Ok()) << ToJson(msg->Last());
		const std::vector<LoopbackServer::Request> asked = server.Requests();
		ASSERT_EQ(2u, asked.size());
		EXPECT_EQ("/Microsoft-Server-ActiveSync", asked[0].target);
		EXPECT_EQ("/regional/Microsoft-Server-ActiveSync", asked[1].target);
		EXPECT_EQ("OPTIONS", asked[1].method);
		EXPECT_EQ("Bearer token-v", asked[1].Header("authorization"));
	}
	{
		// A server that redirects again is not followed for ever.
		DispatcherFixture f;
		LoopbackServer server;
		server.Answer(451, "x-ms-location: " + server.Url() + "/a\r\n");
		server.Answer(451, "X-MS-Location: " + server.Url() + "/b\r\n");
		server.Answer(200);
		FakeMessagePtr msg = f.Call("validateAccount", ValidatePayload(server.Url()));
		EXPECT_TRUE(msg->Failed());
		EXPECT_EQ("Unexpected server response: HTTP 451", msg->ErrorText());
		EXPECT_EQ(2u, server.Requests().size());
	}
	{
		// 451 with nowhere to go.
		DispatcherFixture f;
		LoopbackServer server;
		server.Answer(451, "X-MS-Location:    \r\nX-Other: 1\r\n");
		FakeMessagePtr msg = f.Call("validateAccount", ValidatePayload(server.Url()));
		EXPECT_TRUE(msg->Failed());
		EXPECT_EQ("Unexpected server response: HTTP 451", msg->ErrorText());
		EXPECT_EQ(1u, server.Requests().size());
	}
}

// ---------------------------------------------------------------------------
// getAuthorizeUrl, exchangeCode
// ---------------------------------------------------------------------------

// The first step of the sign-in: the address to open and the PKCE verifier
// the caller hands back with the code.
TEST(EasDispatcherOAuthTest, GetAuthorizeUrlGivesTheUrlAndItsVerifier)
{
	DispatcherFixture f;
	FakeMessagePtr msg = f.Call("getAuthorizeUrl", "{}");
	ASSERT_TRUE(msg->Ok());
	const std::string url = StrOf(msg->Last(), "url");
	const std::string verifier = StrOf(msg->Last(), "codeVerifier");

	EXPECT_EQ(0u, url.find(EAS_OAUTH_AUTHORIZE_URL "?client_id=" EAS_OAUTH_CLIENT_ID "&response_type=code")) << url;
	// RFC 7636: 43 to 128 characters.
	EXPECT_GE(verifier.size(), 43u);
	EXPECT_LE(verifier.size(), 128u);
	// The challenge in the address is the one of this verifier.
	EXPECT_NE(std::string::npos,
			  url.find("&code_challenge=" + EasOAuth::ComputeCodeChallengeS256(verifier)
					   + "&code_challenge_method=S256")) << url;
	EXPECT_NE(std::string::npos, url.find("EAS.AccessAsUser.All")) << url;

	// A new verifier each time.
	FakeMessagePtr again = f.Call("getAuthorizeUrl", "[]");
	ASSERT_TRUE(again->Ok());
	EXPECT_NE(verifier, StrOf(again->Last(), "codeVerifier"));
	EXPECT_NE(url, StrOf(again->Last(), "url"));
}

// Without a code there is nothing to redeem, and nobody is asked.
TEST(EasDispatcherOAuthTest, ExchangeCodeWithoutACodeIsRefused)
{
	const char* const payloads[] = {
		"{}", "{\"code\":\"\"}", "{\"code\":null}", "{\"code\":17,\"codeVerifier\":\"v\"}",
		"{\"codeVerifier\":\"v\"}", "{\"code\":{\"code\":\"c\"}}", "[\"code\"]"
	};
	for (size_t i = 0; i < sizeof(payloads) / sizeof(payloads[0]); ++i) {
		SCOPED_TRACE(payloads[i]);
		DispatcherFixture f;
		FakeMessagePtr msg = f.Call("exchangeCode", payloads[i]);
		EXPECT_EQ("{\"errorCode\":\"NO_CODE\",\"returnValue\":false}", ToJson(msg->Last()));
		EXPECT_EQ(1u, msg->Count());
	}
}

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
// The two places where the dispatcher itself runs curl on the calling thread,
// the validateAccount probe and the attachment Fetch, are pointed at an HTTP
// server on 127.0.0.1 inside the test (LoopbackServer).

#include <gtest/gtest.h>
#include "EasOAuth.h"
#include "dispatcher/LoopbackServer.h"
#include "dispatcher/TestDispatcher.h"
#include "wbxml/WbxmlEncoder.h"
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

// The server's answer to ItemOperations Fetch: the data as base64 text.
std::string FetchReply(const std::string& contentType, const std::string& base64, int fetchStatus = 1)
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
		if (!contentType.empty()) {
			encoder.Text(EasTagCode::AirSyncBase_ContentType, contentType);
		}
		encoder.Text(EasTagCode::ItemOperations_Data, base64);
		encoder.EndTag(EasTagCode::ItemOperations_Properties);
	}
	encoder.EndTag(EasTagCode::ItemOperations_Fetch);
	encoder.EndTag(EasTagCode::ItemOperations_Response);
	encoder.EndTag(EasTagCode::ItemOperations_ItemOperations);
	const std::vector<unsigned char> wbxml = encoder.GetWbxml();
	return std::string(wbxml.begin(), wbxml.end());
}

// "hello attachment"
const char* const kData = "aGVsbG8gYXR0YWNobWVudA==";

bool Exists(const std::string& path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0;
}

// A download up to the point where the mail has been read from the database:
// the server is asked next.
struct DownloadFixture : public DispatcherFixture
{
	explicit DownloadFixture(const char* payload = kDownload)
	{
		client = WarmClient("account-1", server.Url());
		msg = Call("downloadAttachment", payload);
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
	f.service.Reply("get", 0, kEmailReply);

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
	WbxmlNode request;
	ASSERT_TRUE(ParseWbxml(std::vector<unsigned char>(asked[0].body.begin(), asked[0].body.end()), request));
	EXPECT_EQ(EasTagCode::ItemOperations_ItemOperations, request.tag);
	EXPECT_EQ("Mailbox", request.Text(EasTagCode::ItemOperations_Store));
	EXPECT_EQ("5%3a17%3a0", request.Text(EasTagCode::AirSyncBase_FileReference));

	// The file: named after the mail's server id and the part, with the
	// extension of the type the server gave.
	const std::string path = f.root + "/account-1/att_5_17_part-2.png";
	EXPECT_EQ("hello attachment", ReadFile(path));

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
		f.service.Reply("get", 0, kEmailReply);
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
			f.service.Reply("get", 0, kEmailReply);
			EXPECT_EQ(0u, f.msg->Count());
			f.service.Reply("merge", 0, "{\"returnValue\":false,\"errorCode\":-3962,\"errorText\":\"db: quota exceeded\"}");
		} else {
			// The merge cannot be made (0) or cannot be sent (2).
			if (how == 0) {
				f.service.FailNextCreate();
			} else {
				f.service.FailNextSend();
			}
			f.service.Reply("get", 0, kEmailReply);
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
		f.service.Reply("get", 0, ("{\"returnValue\":true,\"results\":[{\"_id\":\"email-1\",\"serverId\":\"5:17\","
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
		f.service.Reply("get", 0, "{\"returnValue\":true,\"results\":[{\"_id\":\"email-1\",\"serverId\":\"5:17\","
								  "\"parts\":[{\"_id\":\"part-2\",\"section\":\"ref\",\"mimeType\":\"IMAGE/GIF\"}]}]}");
		EXPECT_TRUE(Exists(f.root + "/account-1/att_5_17_part-2.GIF"));
	}
	// No server id: the mail's database id. A part id with a path in it.
	{
		DownloadFixture f("{\"accountId\":\"account-1\",\"emailId\":\"++Mail/1\",\"partId\":\"../../part\"}");
		f.server.Answer(200, "", FetchReply("image/png", kData));
		f.service.Reply("get", 0, "{\"returnValue\":true,\"results\":[{\"_id\":\"++Mail/1\","
								  "\"parts\":[{\"_id\":\"../../part\",\"section\":\"ref\"}]}]}");
		EXPECT_EQ("hello attachment", ReadFile(f.root + "/account-1/att___Mail_1_.._.._part.png"));
	}
	// Neither a server id nor a database id to name it by.
	{
		DownloadFixture f("{\"accountId\":\"account-1\",\"emailId\":\"\",\"partId\":\"part-2\"}");
		f.server.Answer(200, "", FetchReply("image/png", kData));
		f.service.Reply("get", 0, "{\"returnValue\":true,\"results\":[{\"parts\":[{\"_id\":\"part-2\",\"section\":\"ref\"}]}]}");
		EXPECT_EQ("hello attachment", ReadFile(f.root + "/account-1/att_att_part-2.png"));
	}
}

// A part id that is a number is taken as its text (the app sends strings).
TEST(EasDispatcherAttachmentTest, APartIdThatIsANumberIsMatchedAsText)
{
	DownloadFixture f("{\"accountId\":\"account-1\",\"emailId\":\"email-1\",\"partId\":7}");
	f.server.Answer(200, "", FetchReply("image/png", kData));
	f.service.Reply("get", 0, "{\"returnValue\":true,\"results\":[{\"_id\":\"email-1\",\"serverId\":\"9\","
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
		f.service.Reply("get", 0, cases[i].reply);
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
		f.service.Reply("get", 0, kEmailReply);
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
	f.service.Reply("get", 0, kEmailReply);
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
	f.service.Reply("get", 0, kEmailReply);
	f.service.Reply("merge", 1, "{\"returnValue\":true}");
	f.service.Reply("merge", 0, "{\"returnValue\":true}");

	EXPECT_EQ(f.root + "/account-1/att_5_17_part-2.png", StrOf(f.msg->Last(), "path"));
	EXPECT_EQ(f.root + "/account-1/att_5_18_part-9.txt", StrOf(other->Last(), "path"));
	EXPECT_EQ("second", ReadFile(f.root + "/account-1/att_5_18_part-9.txt"));
	EXPECT_EQ("hello attachment", ReadFile(f.root + "/account-1/att_5_17_part-2.png"));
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

// @@@LICENSE
//
//      Copyright (c) 2010-2013 LG Electronics, Inc.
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

#include "email/PreviewTextGenerator.h"
#include <gtest/gtest.h>

using namespace std;

TEST(PreviewTextGeneratorTest, TestStrip)
{
	string out = PreviewTextGenerator::GeneratePreviewText("A <style>foobar</style> B", 100, true);
	EXPECT_EQ( "A B", out );

	out = PreviewTextGenerator::GeneratePreviewText("A<br>B", 100, true);
	EXPECT_EQ( "A B", out );

	out = PreviewTextGenerator::GeneratePreviewText("A      B", 100, true);
	EXPECT_EQ( "A B", out );

	out = PreviewTextGenerator::GeneratePreviewText("A <a href", 100, true);
	EXPECT_EQ( "A", out );

	out = PreviewTextGenerator::GeneratePreviewText("A <span style=\"rgb(1,2,3)\"> B", 100, true);
	EXPECT_EQ( "A B", out );

	out = PreviewTextGenerator::GeneratePreviewText("A <b>B</b> C", 100, true);
	EXPECT_EQ( "A B C", out );
}

// Each of these is the shape of a newsletter whose preview showed markup or CSS.
TEST(PreviewTextGeneratorTest, TestStripComments)
{
	// Outlook's conditional comment: its <o:PixelsPerInch> left a "96"
	string out = PreviewTextGenerator::GeneratePreviewText(
		"<!--[if gte mso 9]><xml><o:OfficeDocumentSettings><o:PixelsPerInch>96</o:PixelsPerInch>"
		"</o:OfficeDocumentSettings></xml><![endif]--> Hello", 100, true);
	EXPECT_EQ( "Hello", out );

	// CSS hidden in a comment, with '>' in a selector
	out = PreviewTextGenerator::GeneratePreviewText("A <!-- td > p { margin:0 } --> B", 100, true);
	EXPECT_EQ( "A B", out );

	// A comment the buffer ends in
	out = PreviewTextGenerator::GeneratePreviewText("A <!-- .card { width:100%;", 100, true);
	EXPECT_EQ( "A", out );
}

TEST(PreviewTextGeneratorTest, TestStripUnclosedBlocks)
{
	// The buffer ends inside a style block: none of its CSS is text
	string out = PreviewTextGenerator::GeneratePreviewText("A <style type=\"text/css\">\np{ margin:10px 0; }", 100, true);
	EXPECT_EQ( "A", out );

	out = PreviewTextGenerator::GeneratePreviewText("<html><head><meta charset=\"utf-8\"><style>h1 { color:red }</style>", 100, true);
	EXPECT_EQ( "", out );

	// Closed blocks across lines, and a title
	out = PreviewTextGenerator::GeneratePreviewText(
		"<html><head>\n<title>Shop</title>\n<style>\n@media screen { a { color: red } }\n</style>\n</head>\n<body>Hello</body>", 100, true);
	EXPECT_EQ( "Hello", out );

	// A title with no head around it
	out = PreviewTextGenerator::GeneratePreviewText("<html><title>Shop</title><p>Hello</p>", 100, true);
	EXPECT_EQ( "Hello", out );

	// A mailer that puts the body inside the head ends the head at the body
	out = PreviewTextGenerator::GeneratePreviewText("<head><style>p{}</style><body><p>Hello</p></body></head>", 100, true);
	EXPECT_EQ( "Hello", out );

	// <header> is not <head>
	out = PreviewTextGenerator::GeneratePreviewText("<header>Top</header> Text", 100, true);
	EXPECT_EQ( "Top Text", out );

	// Plain text keeps what looks like markup
	out = PreviewTextGenerator::GeneratePreviewText("Use <!-- and <style> in HTML", 100, false);
	EXPECT_EQ( "Use <!-- and <style> in HTML", out );
}

TEST(PreviewTextGeneratorTest, TestInvisiblePadding)
{
	// A newsletter's preview padding, as entities and as UTF-8
	string out = PreviewTextGenerator::GeneratePreviewText(
		"Trips to Mallorca &#847; &zwnj; &nbsp; &#8199; &#65279; &#847; &zwnj; &nbsp; &#8199; &#65279; <p>Book now</p>", 100, true);
	EXPECT_EQ( "Trips to Mallorca Book now", out );

	out = PreviewTextGenerator::GeneratePreviewText(
		"Deal\xCD\x8F\xCD\x8F\xE2\x80\x8C\xC2\xAD \xE2\x80\x87\xEF\xBB\xBF of\xE2\x81\xA0 the\xE2\x80\x8B day", 100, false);
	EXPECT_EQ( "Deal of the day", out );

	// Blank Braille patterns and Hangul fillers
	out = PreviewTextGenerator::GeneratePreviewText("Gift \xE2\xA0\x80 \xE2\xA0\x80 \xE3\x85\xA4 \xE2\xA0\x80 inside", 100, false);
	EXPECT_EQ( "Gift inside", out );

	// A Braille letter is kept
	out = PreviewTextGenerator::GeneratePreviewText("\xE2\xA0\x81 dot", 100, false);
	EXPECT_EQ( "\xE2\xA0\x81 dot", out );

	// Other text of more than one byte is kept
	out = PreviewTextGenerator::GeneratePreviewText("Caf\xC3\xA9 \xE2\x80\x9Cxiaomi\xE2\x80\x9D \xE2\x82\xAC" "5", 100, false);
	EXPECT_EQ( "Caf\xC3\xA9 \xE2\x80\x9Cxiaomi\xE2\x80\x9D \xE2\x82\xAC" "5", out );
}

TEST(PreviewTextGeneratorTest, TestSourceSize)
{
	// A preview is cut from the text after a head far longer than the 8 KB
	// that used to be read
	string html = "<html><head><style>" + string(40000, ' ') + "p { margin:0 }</style></head><body>Hello</body>";
	ASSERT_LE( html.size(), PreviewTextGenerator::SOURCE_SIZE );
	string out = PreviewTextGenerator::GeneratePreviewText(html.substr(0, PreviewTextGenerator::SOURCE_SIZE), 100, true);
	EXPECT_EQ( "Hello", out );
}

TEST(PreviewTextGeneratorTest, TestReplaceEntities)
{
	string out;

	out = PreviewTextGenerator::ReplaceEntities("Copyright &#169; 2010");
	EXPECT_EQ( "Copyright \xc2\xa9 2010", out );

	out = PreviewTextGenerator::ReplaceEntities("Copyright &#xA9; 2010");
	EXPECT_EQ( "Copyright \xc2\xa9 2010", out );

	out = PreviewTextGenerator::ReplaceEntities("Copyright &copy; 2010");
	EXPECT_EQ( "Copyright \xc2\xa9 2010", out );

	// Bad entity: null char
	out = PreviewTextGenerator::ReplaceEntities("Bad entity &#00;");
	EXPECT_EQ( "Bad entity &#00;", out );

	// Bad entity: foo is not a number
	out = PreviewTextGenerator::ReplaceEntities("Bad entity &#foo; and &#xfoo;");
	EXPECT_EQ( "Bad entity &#foo; and &#xfoo;", out );
}

TEST(PreviewTextGeneratorTest, TestTruncateUTF8)
{
	string text;

	// Nihongo (Japanese). Three characters which are three bytes each in UTF-8 form.
	text = "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e";
	PreviewTextGenerator::TruncateUTF8(text, 7);

	// Should get truncated to two characters with no incomplete UTF-8 sequences.
	EXPECT_EQ( "\xe6\x97\xa5\xe6\x9c\xac", text );
}

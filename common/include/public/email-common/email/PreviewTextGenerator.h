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

#ifndef PREVIEWTEXTGENERATOR_H_
#define PREVIEWTEXTGENERATOR_H_

#include <cstddef>
#include <string>

class PreviewTextGenerator {
public:
	// How much of the start of a body the preview is made from. Newsletters
	// often carry more than 8 KB of <head> and CSS before their first word, so
	// with the 8 KB this used to be their preview was cut out of the CSS.
	static constexpr size_t SOURCE_SIZE = 128 * 1024;

	static std::string GeneratePreviewText(const std::string& text, size_t maxLength, bool html);
	static void TruncateUTF8(std::string& s, size_t maxLength);
	static std::string ReplaceEntities(const std::string& text);

private:
	PreviewTextGenerator();
};

#endif /* PREVIEWTEXTGENERATOR_H_ */

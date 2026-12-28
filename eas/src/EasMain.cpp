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

// The process entry point, kept out of the mojomail-eas-core object library so
// the unit tests (which provide their own gtest main) can link every other
// service object without clashing with this main(). Mirrors imap/src/ImapMain.cpp.

#include "EasServiceApp.h"

#include <curl/curl.h>

int main(int argc, char** argv)
{
    // MUST happen once, before any curl_easy_* use, and before other threads start.
    // Without it the SSL backend's internal init can be left incomplete, causing a
    // NULL deref deep in the OpenSSL handshake on the first HTTPS connect (curl
    // auto-inits on curl_easy_init() otherwise, but not reliably enough for this
    // build/version combination).
    curl_global_init(CURL_GLOBAL_ALL);

    EasServiceApp app;
    return app.main(argc, argv);
}

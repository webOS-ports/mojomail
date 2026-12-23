// @@@LICENSE
//
//      Copyright (c) 2024 WebOS Ports Project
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

#include "EasOAuth.h"
#include "core/MojObject.h"
#include <curl/curl.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <cstring>
#include <cstdio>

namespace {

// --- base64url (RFC 4648 sec.5), no padding — PKCE and JWT segments both use this. ---
std::string Base64UrlEncode(const unsigned char* data, size_t len)
{
    static const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= len) {
        unsigned v = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
        out += tbl[(v >> 18) & 0x3F]; out += tbl[(v >> 12) & 0x3F];
        out += tbl[(v >> 6) & 0x3F];  out += tbl[v & 0x3F];
        i += 3;
    }
    size_t rem = len - i;
    if (rem == 1) {
        unsigned v = data[i] << 16;
        out += tbl[(v >> 18) & 0x3F]; out += tbl[(v >> 12) & 0x3F];
    } else if (rem == 2) {
        unsigned v = (data[i] << 16) | (data[i + 1] << 8);
        out += tbl[(v >> 18) & 0x3F]; out += tbl[(v >> 12) & 0x3F]; out += tbl[(v >> 6) & 0x3F];
    }
    return out;   // no '=' padding — PKCE/JWT both expect unpadded base64url
}

int B64UrlVal(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-') return 62;
    if (c == '_') return 63;
    return -1;
}

std::string Base64UrlDecode(const std::string& in)
{
    std::string out;
    out.reserve((in.size() * 3) / 4 + 3);
    int buf = 0, bits = 0;
    for (size_t i = 0; i < in.size(); ++i) {
        int v = B64UrlVal(in[i]);
        if (v < 0) continue;   // skip '=' padding or stray whitespace
        buf = (buf << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += (char)((buf >> bits) & 0xFF);
        }
    }
    return out;
}

// --- curl response buffering, same pattern as EasBusDispatcher's probe helper ---
size_t WriteCb(char* ptr, size_t sz, size_t n, void* ud)
{
    std::string* out = static_cast<std::string*>(ud);
    out->append(ptr, sz * n);
    return sz * n;
}

std::string UrlEncode(CURL* curl, const std::string& s)
{
    char* e = curl_easy_escape(curl, s.c_str(), (int)s.size());
    std::string out = e ? e : "";
    if (e) curl_free(e);
    return out;
}

// POST application/x-www-form-urlencoded to the token endpoint and parse the JSON
// response into an EasOAuthTokenResult. `form` is already fully urlencoded key=val&...
EasOAuthTokenResult PostTokenRequest(const std::string& form)
{
    EasOAuthTokenResult result;

    CURL* curl = curl_easy_init();
    if (!curl) { result.error = "curl_init_failed"; return result; }

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, EAS_OAUTH_TOKEN_URL);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, form.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)form.size());
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_CAINFO, "/etc/ssl/certs/ca-certificates.crt");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);

    struct curl_slist* headers = NULL;
    headers = curl_slist_append(headers, "Content-Type: application/x-www-form-urlencoded");
    headers = curl_slist_append(headers, "Accept: application/json");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    CURLcode res = curl_easy_perform(curl);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        result.error = "transport_error";
        result.errorDescription = curl_easy_strerror(res);
        return result;
    }

    MojObject obj;
    if (obj.fromJson(response.c_str(), response.size()) != MojErrNone) {
        result.error = "bad_response";
        result.errorDescription = "Token endpoint returned non-JSON";
        return result;
    }

    MojString s;
    bool found = false;
    if (obj.get("error", s, found) == MojErrNone && found) {
        result.error = s.data();
        if (obj.get("error_description", s, found) == MojErrNone && found) {
            result.errorDescription = s.data();
        }
        return result;
    }

    if (obj.get("access_token", s, found) == MojErrNone && found) {
        result.accessToken = s.data();
    }
    if (obj.get("refresh_token", s, found) == MojErrNone && found) {
        result.refreshToken = s.data();
    }
    if (obj.get("id_token", s, found) == MojErrNone && found) {
        result.idToken = s.data();
    }
    MojInt64 expires = 0;
    if (obj.get("expires_in", expires)) {
        result.expiresIn = expires;
    }
    result.ok = !result.accessToken.empty();
    if (!result.ok) {
        result.error = "no_access_token";
        result.errorDescription = "Token endpoint response had no access_token";
    }
    return result;
}

} // namespace

namespace EasOAuth {

std::string GenerateCodeVerifier()
{
    unsigned char raw[32];
    if (RAND_bytes(raw, sizeof(raw)) != 1) {
        // RAND_bytes failing means the PRNG isn't seeded — extremely unlikely on a
        // running Linux system (reads /dev/urandom), but never hand back a
        // predictable verifier if it somehow happens.
        return "";
    }
    return Base64UrlEncode(raw, sizeof(raw));
}

std::string ComputeCodeChallengeS256(const std::string& verifier)
{
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(verifier.data()), verifier.size(), digest);
    return Base64UrlEncode(digest, SHA256_DIGEST_LENGTH);
}

std::string BuildAuthorizeUrl(std::string& outCodeVerifier)
{
    outCodeVerifier = GenerateCodeVerifier();
    std::string challenge = ComputeCodeChallengeS256(outCodeVerifier);

    CURL* curl = curl_easy_init();   // only used here for its urlencode helper
    std::string scopeEnc = curl ? UrlEncode(curl, EAS_OAUTH_SCOPE) : EAS_OAUTH_SCOPE;
    std::string redirectEnc = curl ? UrlEncode(curl, EAS_OAUTH_REDIRECT_URI) : EAS_OAUTH_REDIRECT_URI;
    if (curl) curl_easy_cleanup(curl);

    std::string url = EAS_OAUTH_AUTHORIZE_URL;
    url += "?client_id=" EAS_OAUTH_CLIENT_ID;
    url += "&response_type=code";
    url += "&redirect_uri=" + redirectEnc;
    url += "&response_mode=query";
    url += "&scope=" + scopeEnc;
    url += "&code_challenge=" + challenge;
    url += "&code_challenge_method=S256";
    url += "&prompt=select_account";
    return url;
}

EasOAuthTokenResult ExchangeAuthorizationCode(const std::string& codeIn, const std::string& codeVerifier)
{
    // Accept either a bare code or a full redirect URL (mirrors teams_login.c's
    // teams_oauth_with_code: strip everything up to "code=" and stop at the next '&').
    std::string code = codeIn;
    size_t cp = code.find("code=");
    if (cp != std::string::npos) {
        code = code.substr(cp + 5);
        size_t amp = code.find('&');
        if (amp != std::string::npos) { code = code.substr(0, amp); }
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        EasOAuthTokenResult r; r.error = "curl_init_failed"; return r;
    }

    std::string form;
    form += "client_id=" EAS_OAUTH_CLIENT_ID;
    form += "&grant_type=authorization_code";
    form += "&code=" + UrlEncode(curl, code);
    form += "&redirect_uri=" + UrlEncode(curl, EAS_OAUTH_REDIRECT_URI);
    form += "&code_verifier=" + UrlEncode(curl, codeVerifier);
    form += "&scope=" + UrlEncode(curl, EAS_OAUTH_SCOPE);
    curl_easy_cleanup(curl);

    return PostTokenRequest(form);
}

EasOAuthTokenResult RefreshTokens(const std::string& refreshToken)
{
    CURL* curl = curl_easy_init();
    if (!curl) {
        EasOAuthTokenResult r; r.error = "curl_init_failed"; return r;
    }

    std::string form;
    form += "client_id=" EAS_OAUTH_CLIENT_ID;
    form += "&grant_type=refresh_token";
    form += "&refresh_token=" + UrlEncode(curl, refreshToken);
    form += "&scope=" + UrlEncode(curl, EAS_OAUTH_SCOPE);
    curl_easy_cleanup(curl);

    return PostTokenRequest(form);
}

std::string ExtractEmailFromIdToken(const std::string& idToken)
{
    // JWT = base64url(header).base64url(payload).base64url(signature). We only need
    // the payload claims; signature verification is unnecessary here since the token
    // just arrived directly from login.microsoftonline.com over TLS (not a token
    // an untrusted party could have forged and handed to us).
    size_t p1 = idToken.find('.');
    if (p1 == std::string::npos) return "";
    size_t p2 = idToken.find('.', p1 + 1);
    if (p2 == std::string::npos) return "";
    std::string payload = idToken.substr(p1 + 1, p2 - p1 - 1);
    std::string json = Base64UrlDecode(payload);
    if (json.empty()) return "";

    MojObject obj;
    if (obj.fromJson(json.c_str(), json.size()) != MojErrNone) return "";

    MojString s;
    bool found = false;
    if (obj.get("preferred_username", s, found) == MojErrNone && found) return s.data();
    if (obj.get("upn", s, found) == MojErrNone && found) return s.data();
    if (obj.get("email", s, found) == MojErrNone && found) return s.data();
    return "";
}

} // namespace EasOAuth

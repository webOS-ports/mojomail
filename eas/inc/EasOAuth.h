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

#ifndef EASOAUTH_H_
#define EASOAUTH_H_

#include <string>

/**
 * EasOAuth - Microsoft identity platform (Entra ID / Azure AD v2.0) OAuth2 for EAS
 * modern auth, authorization-code + PKCE flow (public client, no client secret).
 *
 * Mirrors the mechanics of messaging/teams/plugin/purple-teams/teams_login.c
 * (same login.microsoftonline.com endpoints, same "nativeclient" redirect sentinel
 * trick to avoid hosting a redirect page), but scoped to EAS.AccessAsUser.All
 * instead of the Teams/Skype resource, and driven by the generic cloud-auth
 * customUI (com.palm.app.cloud-auth) rather than a plugin-specific webview.
 *
 * TODO before this works against a real tenant: register a PUBLIC client app in
 * Entra ID (portal.azure.com / entra.microsoft.com -> App registrations -> New
 * registration -> "Accounts in any organizational directory and personal Microsoft
 * accounts", platform "Mobile and desktop applications", redirect URI exactly
 * EAS_OAUTH_REDIRECT_URI below), grant it the delegated API permission
 * "Office 365 Exchange Online" -> "EAS.AccessAsUser.All" (+ openid/profile/
 * offline_access, usually pre-consented), and replace EAS_OAUTH_CLIENT_ID with the
 * real Application (client) ID. A free Microsoft 365 Developer Program tenant
 * (developer.microsoft.com/microsoft-365/dev-program) is the easiest place to do
 * this without touching a production tenant.
 */

#define EAS_OAUTH_CLIENT_ID     "00000000-0000-0000-0000-000000000000"  // TODO: replace with real Entra ID app registration
#define EAS_OAUTH_TENANT        "common"   // work/school AND personal Microsoft accounts
#define EAS_OAUTH_SCOPE         "https://outlook.office365.com/EAS.AccessAsUser.All offline_access openid profile"
#define EAS_OAUTH_REDIRECT_URI  "https://login.microsoftonline.com/common/oauth2/nativeclient"
#define EAS_OAUTH_AUTHORIZE_URL "https://login.microsoftonline.com/" EAS_OAUTH_TENANT "/oauth2/v2.0/authorize"
#define EAS_OAUTH_TOKEN_URL     "https://login.microsoftonline.com/" EAS_OAUTH_TENANT "/oauth2/v2.0/token"

struct EasOAuthTokenResult
{
    bool ok;
    std::string accessToken;
    std::string refreshToken;   // empty if the server didn't issue a new one (keep the old one)
    std::string idToken;
    long long expiresIn;        // seconds
    std::string error;          // OAuth2 "error" field on failure (e.g. "invalid_grant")
    std::string errorDescription;

    EasOAuthTokenResult() : ok(false), expiresIn(0) {}
};

namespace EasOAuth {

// Cryptographically random PKCE code_verifier (43 chars, base64url of 32 random bytes).
std::string GenerateCodeVerifier();

// base64url(SHA256(verifier)), per RFC 7636 S256.
std::string ComputeCodeChallengeS256(const std::string& verifier);

// Builds the full /authorize URL (PKCE S256, prompt=select_account). codeVerifier is
// generated internally and returned via outCodeVerifier so the caller can hand it back
// unchanged at exchange time (this service instance may be re-spawned in between).
std::string BuildAuthorizeUrl(std::string& outCodeVerifier);

// Authorization code -> tokens (grant_type=authorization_code, PKCE code_verifier).
// `code` may be a bare code or a full redirect URL containing "code=..." (either works;
// the caller in EasBusDispatcher passes through whatever cloud-auth captured).
EasOAuthTokenResult ExchangeAuthorizationCode(const std::string& code, const std::string& codeVerifier);

// refresh_token -> new tokens (grant_type=refresh_token). Used both for a proactive
// refresh before expiry and reactively after a 401 from the EAS endpoint.
EasOAuthTokenResult RefreshTokens(const std::string& refreshToken);

// Best-effort extraction of the "preferred_username"/"upn"/"email" claim from an OIDC
// id_token (JWT) so we can name the account without a separate Graph call — we only
// requested the EAS resource scope, not Graph, so no other identity source is available.
// Returns "" if the token is absent/malformed/has no such claim; never throws.
std::string ExtractEmailFromIdToken(const std::string& idToken);

} // namespace EasOAuth

#endif /* EASOAUTH_H_ */

// Microsoft account / Xbox Live sign-in for xHome streaming (port of poc/xbox_auth.py).
//
// Chain: device code (microsoft.com/link) -> MSA token -> Xbox user token -> XSTS (gssv RP)
//        -> xhome gsToken + region baseUri. Sessions also need a console "transfer token"
//        from login.live.com for their /connect step.
#pragma once

#include <functional>
#include <stdexcept>
#include <string>

namespace xs {

struct XhomeToken {
    std::string gs_token;   // Bearer token for the xHome REST API
    std::string base_uri;   // e.g. https://uks.core.gssv-play-prodxhome.xboxlive.com
    std::string region;
    double expires = 0;     // unix time
};

class Auth {
public:
    // Called with (verification_uri, user_code, seconds until the code expires) when the user needs to sign in.
    using CodeCallback = std::function<void(const std::string &uri, const std::string &code, int expires_in)>;
    // Polled while waiting; return true to abandon sign-in (login() then throws Cancelled).
    using CancelCheck = std::function<bool()>;
    struct Cancelled : std::runtime_error {
        Cancelled() : std::runtime_error("Sign-in cancelled") {}
    };
    struct Expired : std::runtime_error {
        Expired() : std::runtime_error("Sign-in code expired") {}
    };

    explicit Auth(std::string token_file);

    bool has_refresh_token() const { return !refresh_token_.empty(); }

    // Interactive sign-in; blocks until the user enters the code. Throws Expired, Cancelled or on failure.
    void login(const CodeCallback &on_code, const CancelCheck &cancelled = {});

    // Forget the account: deletes the token file.
    void sign_out();

    // Returns a valid xHome token, refreshing via the saved refresh token if needed. Throws on failure.
    const XhomeToken &xhome();

    // Console transfer token for POST {session}/connect. Throws on failure.
    std::string transfer_token();

private:
    void load();
    void save() const;
    std::string refresh_msa();                 // returns MSA access token, rotates refresh token
    void fetch_xhome(const std::string &msa_access_token);

    std::string token_file_;
    std::string refresh_token_;
    XhomeToken xhome_;
};

}  // namespace xs

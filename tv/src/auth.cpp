#include "auth.hpp"

#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <thread>

#include "http.hpp"
#include "log.hpp"

namespace xs {
namespace {

// Public client ID used by xal-node / Greenlight; fine for now, the app should get its own.
const char *kDefaultClientId = "1f907974-e22b-4810-a9de-d9647380c97e";

// $XS_CLIENT_ID overrides the client ID (for testing other app registrations).
const char *client_id() {
    static const char *id = getenv("XS_CLIENT_ID") ? getenv("XS_CLIENT_ID") : kDefaultClientId;
    return id;
}
const char *kScope = "xboxlive.signin openid profile offline_access";
const char *kMsaToken = "https://login.microsoftonline.com/consumers/oauth2/v2.0/token";

const Headers kXblHeaders = {{"x-xbl-contract-version", "1"},
                             {"Origin", "https://www.xbox.com"},
                             {"Referer", "https://www.xbox.com/"}};

double now() {
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

// Payload of a JWT (base64url JSON); null if malformed. Not verified: only used for display.
json jwt_claims(const std::string &jwt) {
    size_t a = jwt.find('.'), b = jwt.find('.', a + 1);
    if (a == std::string::npos || b == std::string::npos) return nullptr;
    std::string in = jwt.substr(a + 1, b - a - 1), out;
    int val = 0, bits = 0;
    for (char c : in) {
        int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26
              : c >= '0' && c <= '9' ? c - '0' + 52 : c == '-' || c == '+' ? 62 : c == '_' || c == '/' ? 63 : -1;
        if (d < 0) break;
        val = (val << 6) | d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += static_cast<char>((val >> bits) & 0xFF);
        }
    }
    return json::parse(out, nullptr, false);
}

[[noreturn]] void fail(const std::string &what, const Response &r) {
    throw std::runtime_error(what + " failed (" + std::to_string(r.status) + "): " +
                             (r.error.empty() ? r.body.substr(0, 300) : r.error));
}

void mkdirs(const std::string &path) {
    for (size_t i = 1; i < path.size(); i++) {
        if (path[i] == '/') mkdir(path.substr(0, i).c_str(), 0700);
    }
}

}  // namespace

Auth::Auth(std::string token_file) : token_file_(std::move(token_file)) { load(); }

void Auth::load() {
    std::ifstream f(token_file_);
    if (!f) return;
    json j = json::parse(f, nullptr, false);
    if (j.is_discarded()) return;
    refresh_token_ = j.value("/msa/refresh_token"_json_pointer, "");
    if (j.contains("xhome")) {
        const auto &x = j["xhome"];
        xhome_ = {x.value("gsToken", ""), x.value("baseUri", ""), x.value("region", ""),
                  x.value("expires", 0.0)};
    }
}

void Auth::save() const {
    json j = {{"msa", {{"refresh_token", refresh_token_}}}};
    if (!xhome_.gs_token.empty()) {
        j["xhome"] = {{"gsToken", xhome_.gs_token}, {"baseUri", xhome_.base_uri},
                      {"region", xhome_.region}, {"expires", xhome_.expires}};
    }
    mkdirs(token_file_);
    int fd = open(token_file_.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) throw std::runtime_error("Can't write " + token_file_);
    std::string s = j.dump(2);
    bool ok = write(fd, s.data(), s.size()) == static_cast<ssize_t>(s.size());
    close(fd);
    if (!ok) throw std::runtime_error("Short write to " + token_file_);
}

void Auth::login(const CodeCallback &on_code, const CancelCheck &cancelled) {
    auto r = http::post_form("https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode",
                             {{"client_id", client_id()}, {"scope", kScope}});
    if (!r.ok()) fail("Device code request", r);
    json dc = r.json_body();
    int expires_in = dc.value("expires_in", 900);
    on_code(dc.value("verification_uri", "https://www.microsoft.com/link"), dc.value("user_code", ""), expires_in);

    int interval = dc.value("interval", 5);
    double deadline = now() + expires_in;
    while (now() < deadline) {
        // Sleep in short steps so a cancel is noticed quickly.
        for (int i = 0; i < interval * 5; i++) {
            if (cancelled && cancelled()) throw Cancelled();
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        auto t = http::post_form(kMsaToken, {{"grant_type", "urn:ietf:params:oauth:grant-type:device_code"},
                                             {"client_id", client_id()},
                                             {"device_code", dc.value("device_code", "")}});
        json tok = t.json_body();
        if (t.ok()) {
            refresh_token_ = tok.value("refresh_token", "");
            xhome_ = {};
            save();  // keep the sign-in even if a later Xbox step fails
            fetch_xhome(tok.value("access_token", ""));
            save();
            return;
        }
        std::string err = tok.is_object() ? tok.value("error", "") : "";
        if (err == "slow_down") interval += 5;
        else if (err != "authorization_pending") fail("Sign-in", t);
    }
    throw Expired();
}

void Auth::sign_out() {
    refresh_token_.clear();
    xhome_ = {};
    if (unlink(token_file_.c_str()) != 0 && errno != ENOENT)
        LOGW("auth", "Could not delete %s: %s", token_file_.c_str(), strerror(errno));
}

std::string Auth::refresh_msa() {
    if (refresh_token_.empty()) throw std::runtime_error("Not signed in");
    auto r = http::post_form(kMsaToken, {{"client_id", client_id()},
                                         {"grant_type", "refresh_token"},
                                         {"refresh_token", refresh_token_},
                                         {"scope", kScope}});
    if (r.status == 400 || r.status == 401) {
        // invalid_grant etc.: the refresh token is no good any more.
        LOGW("auth", "Refresh rejected (%ld): %s", r.status, r.body.substr(0, 200).c_str());
        sign_out();
        throw SignInRejected();
    }
    if (!r.ok()) fail("Token refresh", r);
    json tok = r.json_body();
    refresh_token_ = tok.value("refresh_token", refresh_token_);
    if (tok.contains("id_token")) id_claims_ = jwt_claims(tok.value("id_token", ""));
    save();
    return tok.value("access_token", "");
}

std::string Auth::xbl_user_token(const std::string &msa_access_token) {
    auto u = http::post_json("https://user.auth.xboxlive.com/user/authenticate",
                             {{"Properties", {{"AuthMethod", "RPS"},
                                              {"RpsTicket", "d=" + msa_access_token},
                                              {"SiteName", "user.auth.xboxlive.com"}}},
                              {"RelyingParty", "http://auth.xboxlive.com"},
                              {"TokenType", "JWT"}},
                             kXblHeaders);
    if (!u.ok()) fail("Xbox user auth", u);
    return u.json_body().value("Token", "");
}

Profile Auth::profile() {
    std::string access = refresh_msa();
    std::string user = xbl_user_token(access);
    fetch_xhome_with_user_token(user);  // same refresh serves the stream later
    save();

    Profile p;
    if (id_claims_.is_object()) {
        p.real_name = id_claims_.value("name", "");
        p.email = id_claims_.value("email", id_claims_.value("preferred_username", ""));
    }

    // XSTS for Xbox Live services, then the profile settings.
    auto x = http::post_json("https://xsts.auth.xboxlive.com/xsts/authorize",
                             {{"Properties", {{"SandboxId", "RETAIL"}, {"UserTokens", {user}}}},
                              {"RelyingParty", "http://xboxlive.com"},
                              {"TokenType", "JWT"}},
                             kXblHeaders);
    if (!x.ok()) fail("XSTS (xboxlive)", x);
    json xj = x.json_body();
    json xui = xj["DisplayClaims"]["xui"][0];
    std::string uhs = xui.value("uhs", ""), xid = xui.value("xid", "");
    p.gamertag = xui.value("gtg", "");

    auto r = http::get("https://profile.xboxlive.com/users/xuid(" + xid + ")/profile/settings?settings="
                       "GameDisplayName,Gamertag,ModernGamertag,ModernGamertagSuffix,GameDisplayPicRaw",
                       {{"Authorization", "XBL3.0 x=" + uhs + ";" + xj.value("Token", "")},
                        {"x-xbl-contract-version", "3"},
                        {"Accept", "application/json"}});
    if (!r.ok()) {
        LOGW("auth", "Profile lookup failed (%ld)", r.status);
        return p;
    }
    json body = r.json_body();
    std::map<std::string, std::string> settings;
    for (const auto &s : body["profileUsers"][0]["settings"]) settings[s.value("id", "")] = s.value("value", "");
    std::string modern = settings["ModernGamertag"], suffix = settings["ModernGamertagSuffix"];
    if (!modern.empty()) p.gamertag = suffix.empty() ? modern : modern + "#" + suffix;
    else if (!settings["Gamertag"].empty()) p.gamertag = settings["Gamertag"];
    p.display_name = settings["GameDisplayName"].empty() ? p.gamertag : settings["GameDisplayName"];
    p.picture_url = settings["GameDisplayPicRaw"];
    return p;
}

void Auth::fetch_xhome(const std::string &msa_access_token) {
    fetch_xhome_with_user_token(xbl_user_token(msa_access_token));
}

void Auth::fetch_xhome_with_user_token(const std::string &user_token) {
    auto x = http::post_json("https://xsts.auth.xboxlive.com/xsts/authorize",
                             {{"Properties", {{"SandboxId", "RETAIL"},
                                              {"UserTokens", {user_token}}}},
                              {"RelyingParty", "http://gssv.xboxlive.com/"},
                              {"TokenType", "JWT"}},
                             kXblHeaders);
    if (!x.ok()) fail("XSTS (gssv)", x);

    auto h = http::post_json("https://xhome.gssv-play-prod.xboxlive.com/v2/login/user",
                             {{"token", x.json_body().value("Token", "")}, {"offeringId", "xhome"}},
                             {{"x-gssv-client", "XboxComBrowser"}, {"Cache-Control", "no-store"}});
    if (!h.ok()) fail("xHome login", h);
    json xh = h.json_body();
    for (const auto &region : xh["offeringSettings"]["regions"]) {
        if (region.value("isDefault", false)) {
            xhome_ = {xh.value("gsToken", ""), region.value("baseUri", ""), region.value("name", ""),
                      now() + xh.value("durationInSeconds", 0)};
        }
    }
    if (xhome_.gs_token.empty()) throw std::runtime_error("xHome login: no default region");
    LOGI("auth", "xHome region %s (%s)", xhome_.region.c_str(), xhome_.base_uri.c_str());
}

const XhomeToken &Auth::xhome() {
    if (xhome_.gs_token.empty() || xhome_.expires < now() + 300) {
        fetch_xhome(refresh_msa());
        save();
    }
    return xhome_;
}

std::string Auth::transfer_token() {
    if (refresh_token_.empty()) throw std::runtime_error("Not signed in");
    auto r = http::post_form("https://login.live.com/oauth20_token.srf",
                             {{"client_id", client_id()},
                              {"grant_type", "refresh_token"},
                              {"refresh_token", refresh_token_},
                              {"scope", "service::http://Passport.NET/purpose::PURPOSE_XBOX_CLOUD_CONSOLE_TRANSFER_TOKEN"}});
    if (!r.ok()) fail("Transfer token", r);
    return r.json_body().value("access_token", "");
}

}  // namespace xs

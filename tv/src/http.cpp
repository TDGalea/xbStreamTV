#include "http.hpp"

#include <strings.h>

#include <curl/curl.h>

namespace xs {

json Response::json_body() const {
    if (body.empty()) return nullptr;
    return json::parse(body, nullptr, /*allow_exceptions=*/false);
}

namespace http {
namespace {

std::string g_ca_bundle;

// Microsoft's Azure gateway on xhome.gssv-play-prod rejects some default user agents (403).
const char *kUserAgent = "webos-xbox-stream/0.1";

size_t write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    static_cast<std::string *>(userdata)->append(ptr, size * nmemb);
    return size * nmemb;
}

std::string urlencode(CURL *curl, const std::string &s) {
    char *e = curl_easy_escape(curl, s.c_str(), static_cast<int>(s.size()));
    std::string out = e ? e : "";
    curl_free(e);
    return out;
}

}  // namespace

void global_init() { curl_global_init(CURL_GLOBAL_DEFAULT); }

void set_ca_bundle(const std::string &path) { g_ca_bundle = path; }

Response request(const std::string &method, const std::string &url, const Headers &headers,
                 const std::string &body) {
    Response res;
    CURL *curl = curl_easy_init();
    if (!curl) {
        res.error = "curl_easy_init failed";
        return res;
    }
    curl_slist *hdrs = nullptr;
    bool has_ua = false;
    for (const auto &[k, v] : headers) {
        hdrs = curl_slist_append(hdrs, (k + ": " + v).c_str());
        if (strcasecmp(k.c_str(), "User-Agent") == 0) has_ua = true;
    }
    if (!has_ua) curl_easy_setopt(curl, CURLOPT_USERAGENT, kUserAgent);
    // Don't let curl add "Expect: 100-continue" on POSTs.
    hdrs = curl_slist_append(hdrs, "Expect:");

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    if (method == "POST" || !body.empty()) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    }
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &res.body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    if (!g_ca_bundle.empty()) curl_easy_setopt(curl, CURLOPT_CAINFO, g_ca_bundle.c_str());

    CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK) {
        res.error = curl_easy_strerror(rc);
    } else {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &res.status);
    }
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    return res;
}

Response get(const std::string &url, const Headers &headers) { return request("GET", url, headers); }

Response post_json(const std::string &url, const json &body, Headers headers) {
    headers.emplace("Content-Type", "application/json");
    return request("POST", url, headers, body.is_null() ? std::string() : body.dump());
}

Response post_form(const std::string &url, const std::map<std::string, std::string> &fields,
                   Headers headers) {
    CURL *curl = curl_easy_init();
    std::string body;
    for (const auto &[k, v] : fields) {
        if (!body.empty()) body += '&';
        body += urlencode(curl, k) + '=' + urlencode(curl, v);
    }
    curl_easy_cleanup(curl);
    headers.emplace("Content-Type", "application/x-www-form-urlencoded");
    return request("POST", url, headers, body);
}

}  // namespace http
}  // namespace xs

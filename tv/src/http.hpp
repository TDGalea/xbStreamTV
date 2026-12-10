// Minimal blocking HTTPS client over libcurl.
#pragma once

#include <map>
#include <string>

#include <nlohmann/json.hpp>

namespace xs {

using json = nlohmann::json;
using Headers = std::map<std::string, std::string>;

struct Response {
    long status = 0;          // HTTP status; 0 on transport error
    std::string body;
    std::string error;        // curl error text on transport failure

    bool ok() const { return status >= 200 && status < 300; }
    json json_body() const;   // parsed body, or null if empty/not JSON
};

namespace http {

void global_init();
void set_ca_bundle(const std::string &path);  // empty = curl's default

Response request(const std::string &method, const std::string &url,
                 const Headers &headers = {}, const std::string &body = {});
Response get(const std::string &url, const Headers &headers = {});
Response post_json(const std::string &url, const json &body, Headers headers = {});
Response post_form(const std::string &url, const std::map<std::string, std::string> &fields,
                   Headers headers = {});

}  // namespace http
}  // namespace xs

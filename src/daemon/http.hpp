#pragma once
#include <string>
#include <vector>

// Minimal blocking HTTP client (libcurl). Call off the main thread when the
// network may be slow.
struct HttpResult {
    long status = 0;          // HTTP status, 0 if the request never completed
    std::string body;
    std::string error;        // set when status == 0 (DNS, TLS, timeout, ...)
};

HttpResult http_get(const std::string& url, bool insecure_tls = false, long timeout_s = 20);
HttpResult http_post_json(const std::string& url, const std::string& json,
                          const std::string& auth_header, bool insecure_tls = false);
// Any method (GET/POST/DELETE) with extra "Name: value" headers and an optional JSON body.
HttpResult http_request(const std::string& method, const std::string& url, const std::string& json,
                        const std::vector<std::string>& headers, bool insecure_tls = false,
                        long timeout_s = 20);
// Save the response body to `outfile`; false + `err` on failure.
bool http_download(const std::string& url, const std::string& outfile, bool insecure_tls,
                   std::string& err);
std::string url_encode(const std::string& s);

#include "daemon/http.hpp"

#include <cctype>
#include <cstdio>
#include <curl/curl.h>
#include <mutex>

namespace {

std::once_flag g_init;

size_t to_string(char* p, size_t sz, size_t n, void* ud) {
    static_cast<std::string*>(ud)->append(p, sz * n);
    return sz * n;
}

size_t to_file(char* p, size_t sz, size_t n, void* ud) {
    return std::fwrite(p, sz, n, static_cast<FILE*>(ud)) * sz;
}

CURL* make(const std::string& url, bool insecure, long timeout_s) {
    std::call_once(g_init, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    CURL* c = curl_easy_init();
    if (!c) return nullptr;
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_USERAGENT, "SaM-Music/2.0");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);          // safe in threads
    if (insecure) {                                      // self-signed home servers
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
    }
    return c;
}

HttpResult perform(CURL* c, std::string& body) {
    HttpResult r;
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, to_string);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);
    const CURLcode rc = curl_easy_perform(c);
    if (rc == CURLE_OK) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &r.status);
    else r.error = curl_easy_strerror(rc);
    r.body = std::move(body);
    return r;
}

} // namespace

HttpResult http_get(const std::string& url, bool insecure, long timeout_s) {
    CURL* c = make(url, insecure, timeout_s);
    if (!c) return HttpResult{0, "", "curl init failed"};
    std::string body;
    HttpResult r = perform(c, body);
    curl_easy_cleanup(c);
    return r;
}

HttpResult http_post_json(const std::string& url, const std::string& json,
                          const std::string& auth_header, bool insecure) {
    std::vector<std::string> h;
    if (!auth_header.empty()) h.push_back(auth_header);
    return http_request("POST", url, json, h, insecure, 20);
}

HttpResult http_request(const std::string& method, const std::string& url, const std::string& json,
                        const std::vector<std::string>& headers, bool insecure, long timeout_s) {
    CURL* c = make(url, insecure, timeout_s);
    if (!c) return HttpResult{0, "", "curl init failed"};
    curl_slist* h = nullptr;
    if (!json.empty()) h = curl_slist_append(h, "Content-Type: application/json");
    for (const std::string& line : headers) h = curl_slist_append(h, line.c_str());
    if (h) curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
    if (method == "POST") {
        curl_easy_setopt(c, CURLOPT_POST, 1L);
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, json.c_str());
    } else if (method != "GET") {
        curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method.c_str());
        if (!json.empty()) curl_easy_setopt(c, CURLOPT_POSTFIELDS, json.c_str());
    }
    std::string body;
    HttpResult r = perform(c, body);
    if (h) curl_slist_free_all(h);
    curl_easy_cleanup(c);
    return r;
}

bool http_download(const std::string& url, const std::string& outfile, bool insecure,
                   std::string& err) {
    CURL* c = make(url, insecure, 20);
    if (!c) { err = "curl init failed"; return false; }
    FILE* f = std::fopen(outfile.c_str(), "wb");
    if (!f) { curl_easy_cleanup(c); err = "cannot write file"; return false; }
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, to_file);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
    const CURLcode rc = curl_easy_perform(c);
    long status = 0;
    if (rc == CURLE_OK) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    std::fclose(f);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK) { err = curl_easy_strerror(rc); return false; }
    if (status != 200) { err = "HTTP " + std::to_string(status); return false; }
    return true;
}

std::string url_encode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out.push_back((char)c);
        else { out.push_back('%'); out.push_back(hex[c >> 4]); out.push_back(hex[c & 15]); }
    }
    return out;
}

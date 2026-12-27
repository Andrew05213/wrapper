#include "lite.h"
#include "cJSON.h"
#include "logger.h"
#include "token_cache_io.h"
#include <cstdarg>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <vector>
#include <regex>
#include <fstream>
#include <string>
#include <mutex>

/* ---- dlopen-based libcurl wrapper ---- */
static void* curl_lib = nullptr;
static std::mutex g_curl_mutex;
static void* getCurl() {
    std::lock_guard<std::mutex> lock(g_curl_mutex);
    if (!curl_lib) {
        curl_lib = dlopen("libcurl.so", RTLD_LAZY | RTLD_LOCAL);
        if (!curl_lib) {
            LOG_WARN("curl_library_unavailable");
        }
    }
    return curl_lib;
}
CurlEasy::CurlEasy() : handle(nullptr), ok(false) {
    void* lib = getCurl();
    if (!lib) return;
    typedef void* (*curl_easy_init_t)();
    curl_easy_init_t init = (curl_easy_init_t)dlsym(lib, "curl_easy_init");
    if (!init) { LOG_WARN("curl_easy_init not found"); return; }
    handle = init();
    ok = (handle != nullptr);
    if (ok) {
        ok = setOptInt(CURLOPT_SSL_VERIFYPEER, g_ssl_verify_disabled ? 0 : 1) &&
             setOptInt(CURLOPT_SSL_VERIFYHOST, g_ssl_verify_disabled ? 0 : 2);
        // Explicit CA paths fail closed at perform(), never fall back to a
        // different trust store when the requested file is missing.
        ok = ok && setOptStr(CURLOPT_CAINFO, get_ca_bundle());
        if (network_config::settings().tls == network_config::TlsMode::Require13)
            ok = ok && setOptInt(CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_3);
    }
}

CurlEasy::~CurlEasy() {
    if (handle) {
        void* lib = getCurl();
        if (!lib) return;
        typedef void (*curl_easy_cleanup_t)(void*);
        curl_easy_cleanup_t cleanup = (curl_easy_cleanup_t)dlsym(lib, "curl_easy_cleanup");
        if (cleanup) cleanup(handle);
    }
}

bool CurlEasy::setOptInt(int opt, int val) {
    if (!handle) return false;
    void* lib = getCurl();
    if (!lib) return false;
    typedef int (*curl_easy_setopt_t)(void*, int, ...);
    curl_easy_setopt_t setopt = (curl_easy_setopt_t)dlsym(lib, "curl_easy_setopt");
    return setopt && setopt(handle, opt, static_cast<long>(val)) == 0;
}

bool CurlEasy::setOptStr(int opt, const char* str) {
    if (!handle) return false;
    void* lib = getCurl();
    if (!lib) return false;
    typedef int (*curl_easy_setopt_t)(void*, int, ...);
    curl_easy_setopt_t setopt = (curl_easy_setopt_t)dlsym(lib, "curl_easy_setopt");
    return setopt && setopt(handle, opt, str) == 0;
}

bool CurlEasy::setOptPtr(int opt, void* ptr) {
    if (!handle) return false;
    void* lib = getCurl();
    if (!lib) return false;
    typedef int (*curl_easy_setopt_t)(void*, int, ...);
    curl_easy_setopt_t setopt = (curl_easy_setopt_t)dlsym(lib, "curl_easy_setopt");
    return setopt && setopt(handle, opt, ptr) == 0;
}

int CurlEasy::transfer() {
    if (!ok) return -1;
    void* lib = getCurl();
    if (!lib) return -1;
    typedef int (*curl_easy_perform_t)(void*);
    curl_easy_perform_t perf = (curl_easy_perform_t)dlsym(lib, "curl_easy_perform");
    return perf ? perf(handle) : -1;
}

bool CurlEasy::perform() {
    return transfer() == 0;
}

bool CurlEasy::performGet(int timeout_ms) {
    if (timeout_ms <= 0 || !setOptInt(CURLOPT_HTTPGET, 1) ||
        !setOptInt(CURLOPT_TIMEOUT_MS, timeout_ms)) return false;
    if (network_config::settings().tls != network_config::TlsMode::Auto) return perform();

    // Only Lite-owned GETs can opt into a second handshake. A redirect may
    // fail at TLS after the first request has already reached a server.
    using namespace std::chrono;
    const auto start = steady_clock::now();
    if (!setOptInt(CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_3)) return false;
    const int result = transfer();
    if (result == 0) return true;
    if (result != CURLE_SSL_CONNECT_ERROR || getResponseCode() != 0 ||
        infoLong(CURLINFO_REQUEST_SIZE) != 0 || infoLong(CURLINFO_REDIRECT_COUNT) != 0)
        return false;
    const auto elapsed = duration_cast<milliseconds>(steady_clock::now() - start).count();
    if (elapsed >= timeout_ms) return false;
    return setOptInt(CURLOPT_SSLVERSION, 0) &&
           setOptInt(CURLOPT_TIMEOUT_MS, timeout_ms - static_cast<int>(elapsed)) && perform();
}

long CurlEasy::infoLong(int field) {
    if (!handle) return -1;
    void* lib = getCurl();
    if (!lib) return -1;
    typedef int (*curl_easy_getinfo_t)(void*, int, ...);
    curl_easy_getinfo_t gi = (curl_easy_getinfo_t)dlsym(lib, "curl_easy_getinfo");
    if (!gi) return -1;
    long code = 0;
    return gi(handle, field, &code) == 0 ? code : -1;
}

long CurlEasy::getResponseCode() {
    return infoLong(CURLINFO_RESPONSE_CODE);
}

CurlSlist::~CurlSlist() {
    if (list) {
        void* lib = getCurl();
        if (!lib) return;
        typedef void (*curl_slist_free_all_t)(void*);
        curl_slist_free_all_t sf = (curl_slist_free_all_t)dlsym(lib, "curl_slist_free_all");
        if (sf) sf(list);
    }
}

void CurlSlist::append(const char* str) {
    void* lib = getCurl();
    if (!lib) return;
    typedef void* (*curl_slist_append_t)(void*, const char*);
    curl_slist_append_t sa = (curl_slist_append_t)dlsym(lib, "curl_slist_append");
    if (sa) list = sa(list, str);
}

/* ---- Write callback: append to string ---- */
static size_t writeCallback(char* data, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    auto* str = (std::string*)userp;
    str->append(data, total);
    return total;
}

/* ---- Token management (base_dir-aware, atomic writes) ---- */
void TokenCache::load() {
    std::string path = (base_dir.empty() ? "data" : base_dir) + "/token_cache.json";
    std::ifstream f(path);
    if (!f) return;
    std::string content((std::istreambuf_iterator<char>(f)),
                         std::istreambuf_iterator<char>());
    cJSON* root = cJSON_Parse(content.c_str());
    if (!root) return;
    cJSON* dev = cJSON_GetObjectItemCaseSensitive(root, "dev_token");
    cJSON* music = cJSON_GetObjectItemCaseSensitive(root, "music_token");
    cJSON* storefront = cJSON_GetObjectItemCaseSensitive(root, "storefront_id");
    if (cJSON_IsString(dev)) dev_token = dev->valuestring;
    if (cJSON_IsString(music)) music_token = music->valuestring;
    if (cJSON_IsString(storefront)) storefront_id = storefront->valuestring;
    loaded = !dev_token.empty() || !music_token.empty();
    cJSON_Delete(root);
    if (loaded)
        LOG_INFO("token_cache_loaded");
}

bool TokenCache::save() {
    return save(false);
}

bool TokenCache::save(bool login_diagnostics) {
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(cJSON_CreateObject(), &cJSON_Delete);
    const bool ready = root &&
        cJSON_AddStringToObject(root.get(), "dev_token", dev_token.c_str()) &&
        cJSON_AddStringToObject(root.get(), "music_token", music_token.c_str()) &&
        cJSON_AddStringToObject(root.get(), "storefront_id", storefront_id.c_str());
    std::unique_ptr<char, decltype(&cJSON_free)> printed(
        ready ? cJSON_PrintUnformatted(root.get()) : nullptr, &cJSON_free);
    if (!printed) {
        LOG_WARN("failed to serialize token cache");
        if (login_diagnostics)
            report_token_diagnostic(TokenStage::JsonCache, TokenReason::CacheWriteFailed);
        return false;
    }

    std::string path = (base_dir.empty() ? "data" : base_dir) + "/token_cache.json";
    const auto result = replace_token_cache_file(path, printed.get(), strlen(printed.get()));
    if (result != TokenFileResult::Ok) {
        if (result == TokenFileResult::ReplaceFailed) LOG_WARN("failed to replace token cache");
        else LOG_WARN("token_cache_write_failed");
        if (login_diagnostics) report_token_file_failure(TokenStage::JsonCache, result);
        return false;
    }
    LOG_INFO("token cache saved");
    return true;
}

TokenCache g_tokens;

/* ---- Dev token scraping (from music.apple.com) ---- */
std::string AppleApi::getDevToken() {
    CurlEasy curl;
    if (!curl.ok) return "";

    std::string html;
    curl.setOptStr(CURLOPT_URL, "https://music.apple.com");
    curl.setOptPtr(CURLOPT_WRITEFUNCTION, (void*)&writeCallback);
    curl.setOptPtr(CURLOPT_WRITEDATA, &html);
    curl.setOptInt(CURLOPT_FOLLOWLOCATION, 1);
    curl.setOptStr(CURLOPT_USERAGENT, "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36");
    curl.setOptStr(CURLOPT_ACCEPT_ENCODING, "");
    if (!curl.performGet(15000)) { LOG_WARN("devtoken: fetch music.apple.com failed"); return ""; }
    LOG_DEBUG("dev_token_html_received");

    std::regex jsRe("/assets/index~[^/]+\\.js");
    std::smatch match;
    if (!std::regex_search(html, match, jsRe)) { LOG_WARN("devtoken: no js asset in html"); return ""; }
    std::string jsPath = match.str();
    LOG_DEBUG("dev_token_script_selected");

    std::string js;
    CurlEasy jsCurl;
    if (!jsCurl.ok) return "";
    jsCurl.setOptStr(CURLOPT_URL, ("https://music.apple.com" + jsPath).c_str());
    jsCurl.setOptPtr(CURLOPT_WRITEFUNCTION, (void*)&writeCallback);
    jsCurl.setOptPtr(CURLOPT_WRITEDATA, &js);
    jsCurl.setOptInt(CURLOPT_FOLLOWLOCATION, 1);
    jsCurl.setOptStr(CURLOPT_ACCEPT_ENCODING, "");
    if (!jsCurl.performGet(15000)) { LOG_WARN("devtoken: fetch js failed"); return ""; }
    LOG_DEBUG("dev_token_script_received");

    std::regex tokenRe("eyJ[A-Za-z0-9-_=]+\\.[A-Za-z0-9-_=]+\\.[A-Za-z0-9-_=]+");
    std::smatch tokenMatch;
    if (!std::regex_search(js, tokenMatch, tokenRe)) { LOG_WARN("devtoken: no JWT in js"); return ""; }
    LOG_DEBUG("dev_token_received");
    return tokenMatch.str();
}

/* ---- Lyrics ---- */
/* Convert word-timed syllable TTML into line-timed form:
 *   1) itunes:timing="Word" -> "Line"
 *   2) strip per-word <span> wrappers everywhere (main <p> lines as well as
 *      the <text> entries inside <translations> and <transliterations>), so
 *      translations/transliterations stay available in the line-timed output
 *      as whole-sentence text keyed by the same itunes:key (L1..) as the
 *      main lyrics.
 *   3) collapse runs of 2+ spaces to a single space inside <p> and <text>
 *      content (Apple's romanization spans keep double spaces between words;
 *      the main lyrics text is unchanged). */
static std::string collapseSpaces(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool prevSpace = false;
    for (char c : s) {
        if (c == ' ') {
            if (!prevSpace) out += c;
            prevSpace = true;
        } else {
            out += c;
            prevSpace = false;
        }
    }
    return out;
}

static std::string syllableTtmlToPlain(std::string tt) {
    size_t p;
    if ((p = tt.find("itunes:timing=\"Word\"")) != std::string::npos) {
        tt.replace(p, strlen("itunes:timing=\"Word\""), "itunes:timing=\"Line\"");
    }
    /* strip <span ...> and </span> */
    std::string out;
    out.reserve(tt.size());
    for (size_t i = 0; i < tt.size();) {
        if (tt.compare(i, 6, "<span ") == 0) {
            size_t close = tt.find('>', i);
            i = (close == std::string::npos) ? tt.size() : close + 1;
        } else if (tt.compare(i, 7, "</span>") == 0) {
            i += 7;
        } else {
            out += tt[i++];
        }
    }
    tt.swap(out);
    /* normalize spaces inside tag content (<p>, <text>, <span> remnants gone) */
    size_t pos = 0;
    while (pos < tt.size()) {
        size_t open = tt.find('<', pos);
        if (open == std::string::npos) { tt.replace(pos, std::string::npos, collapseSpaces(tt.substr(pos))); break; }
        size_t close = tt.find('>', open);
        if (close == std::string::npos) break;
        /* text between previous '>' and this '<' */
        if (open > pos) tt.replace(pos, open - pos, collapseSpaces(tt.substr(pos, open - pos)));
        pos = close + 1;
    }
    return tt;
}

/* syllable=true  -> word-timed TTML from /syllable-lyrics
 * syllable=false -> line-timed TTML converted in-wrapper from the syllable
 *                   response (Apple's /lyrics endpoint output) */
std::string AppleApi::getLyrics(const std::string& adamId,
                                  const std::string& region,
                                  const std::string& language,
                                  bool syllable,
                                  const std::string& script,
                                  const std::string& devToken,
                                  const std::string& musicToken) {
    CurlEasy curl;
    if (!curl.ok) return "";

    /* Always request the word-timed /syllable-lyrics endpoint; for the
       line-timed form we convert locally (identical to /lyrics). */
    std::string url = strfmt(
        "https://amp-api.music.apple.com/v1/catalog/%s/songs/%s/syllable-lyrics"
        "?l[lyrics]=%s&extend=ttmlLocalizations&l[script]=%s",
        region.c_str(), adamId.c_str(),
        language.c_str(),
        script.empty() ? "en-Latn" : script.c_str());

    std::string resp;
    curl.setOptStr(CURLOPT_URL, url.c_str());
    curl.setOptPtr(CURLOPT_WRITEFUNCTION, (void*)&writeCallback);
    curl.setOptPtr(CURLOPT_WRITEDATA, &resp);
    curl.setOptStr(CURLOPT_USERAGENT, "Music/5.7 Android/10 model/Pixel6GR1YH build/1234 (dt:66)");

    CurlSlist headers;
    headers.append(strfmt("Authorization: Bearer %s", devToken.c_str()).c_str());
    headers.append(strfmt("media-user-token: %s", musicToken.c_str()).c_str());
    headers.append("Origin: https://music.apple.com");
    curl.setOptPtr(CURLOPT_HTTPHEADER, headers.list);

    if (!curl.performGet(15000)) { LOG_WARN("lyrics curl perform failed"); return ""; }
    long lstatus = curl.getResponseCode();
    if (lstatus != 200) {
        LOG_WARN("lyrics_http_status=%ld", lstatus);
        return "";
    }

    cJSON* root = cJSON_Parse(resp.c_str());
    if (!root) { LOG_WARN("lyrics_invalid_json"); return ""; }
    std::string lyrics;
    cJSON* errors = cJSON_GetObjectItemCaseSensitive(root, "errors");
    if (errors && cJSON_GetArraySize(errors) > 0) {
        cJSON_Delete(root);
        LOG_WARN("lyrics_api_error");
        return "";
    }
    cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (cJSON_IsArray(data) && cJSON_GetArraySize(data) > 0) {
        cJSON* first = cJSON_GetArrayItem(data, 0);
        cJSON* attrs = cJSON_GetObjectItemCaseSensitive(first, "attributes");
        cJSON* ttml = cJSON_GetObjectItemCaseSensitive(attrs, "ttmlLocalizations");
        if (cJSON_IsString(ttml) && cJSON_GetStringValue(ttml)) {
            std::string raw = ttml->valuestring;
            if (syllable) {
                lyrics = raw;
            } else {
                /* convert word-timed syllable TTML to the line-timed form
                   that Apple's /lyrics endpoint returns */
                lyrics = syllableTtmlToPlain(raw);
            }
        }
        if (lyrics.empty() && !syllable) {
            /* some tracks only expose plain-text lyrics */
            cJSON* text = cJSON_GetObjectItemCaseSensitive(attrs, "text");
            if (cJSON_IsString(text)) lyrics = text->valuestring;
        }
    }
    cJSON_Delete(root);
    return lyrics;
}

/* ---- WebPlayback ---- */
std::string AppleApi::getWebPlayback(const std::string& adamId,
                                      const std::string& devToken,
                                      const std::string& musicToken) {
    CurlEasy curl;
    if (!curl.ok) return "";

    cJSON* req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "salableAdamId", adamId.c_str());
    char* printed = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    std::string postBody = printed ? printed : "";
    if (printed) cJSON_free(printed);
    std::string resp;
    curl.setOptStr(CURLOPT_URL, "https://play.music.apple.com/WebObjects/MZPlay.woa/wa/webPlayback");
    curl.setOptPtr(CURLOPT_WRITEFUNCTION, (void*)&writeCallback);
    curl.setOptPtr(CURLOPT_WRITEDATA, &resp);
    curl.setOptInt(CURLOPT_TIMEOUT_MS, 15000);
    curl.setOptStr(CURLOPT_POSTFIELDS, postBody.c_str());
    curl.setOptInt(CURLOPT_POST, 1);

    CurlSlist headers;
    /* The webPlayback endpoint requires the media dev token in the
       Authorization header plus the account's music user token. Omitting
       Authorization makes Apple reject the request with
       {"failureType":"2002","customerMessage":"Your session has ended..."}. */
    headers.append(strfmt("Authorization: Bearer %s", devToken.c_str()).c_str());
    headers.append(strfmt("X-Apple-Music-User-Token: %s", musicToken.c_str()).c_str());
    headers.append("Content-Type: application/json");
    headers.append("User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0 Safari/537.36");
    curl.setOptPtr(CURLOPT_HTTPHEADER, headers.list);

    if (!curl.perform()) { LOG_WARN("webplayback curl perform failed"); return ""; }
    long wstatus = curl.getResponseCode();
    if (wstatus != 200) {
        LOG_WARN("webplayback_http_status=%ld", wstatus);
        return "";
    }

    cJSON* root = cJSON_Parse(resp.c_str());
    if (!root) { LOG_WARN("webplayback_invalid_json"); return ""; }
    std::string m3u8;

    cJSON* failureType = cJSON_GetObjectItemCaseSensitive(root, "failureType");
    if (cJSON_IsString(failureType)) {
        LOG_WARN("webplayback_rejected");
        cJSON_Delete(root);
        return "";
    }

    cJSON* errors = cJSON_GetObjectItemCaseSensitive(root, "errors");
    if (errors && cJSON_GetArraySize(errors) > 0) {
        cJSON_Delete(root);
        LOG_WARN("webplayback_api_error");
        return "";
    }

    cJSON* songList = cJSON_GetObjectItemCaseSensitive(root, "songList");
    if (cJSON_IsArray(songList) && cJSON_GetArraySize(songList) > 0) {
        cJSON* first = cJSON_GetArrayItem(songList, 0);
        cJSON* hls = cJSON_GetObjectItemCaseSensitive(first, "hls-playlist-url");
        if (cJSON_IsString(hls)) m3u8 = hls->valuestring;

        if (m3u8.empty()) {
            cJSON* assets = cJSON_GetObjectItemCaseSensitive(first, "assets");
            if (cJSON_IsArray(assets)) {
                int n = cJSON_GetArraySize(assets);
                for (int i = 0; i < n; i++) {
                    cJSON* asset = cJSON_GetArrayItem(assets, i);
                    cJSON* flavor = cJSON_GetObjectItemCaseSensitive(asset, "flavor");
                    if (cJSON_IsString(flavor) && strcmp(flavor->valuestring, "28:ctrp256") == 0) {
                        cJSON* url = cJSON_GetObjectItemCaseSensitive(asset, "URL");
                        if (cJSON_IsString(url)) {
                            m3u8 = url->valuestring;
                            break;
                        }
                    }
                }
            }
        }
    }
    cJSON_Delete(root);
    return m3u8;
}

/* ---- License ---- */
bool AppleApi::getLicense(const std::string& adamId,
                           const std::string& challenge,
                           const std::string& uri,
                           const std::string& devToken,
                           const std::string& musicToken,
                           const std::string& drmType,
                           std::string& outLicense,
                           int& outRenew) {
    CurlEasy curl;
    if (!curl.ok) return false;

    cJSON* req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "challenge", challenge.c_str());
    cJSON_AddStringToObject(req, "uri", uri.c_str());
    /* Only two DRM systems are supported: wv (default) and pr. */
    const char* keySystem = (drmType == "pr") ? "com.microsoft.playready" : "com.widevine.alpha";
    cJSON_AddStringToObject(req, "key-system", keySystem);
    cJSON_AddStringToObject(req, "adamId", adamId.c_str());
    cJSON_AddBoolToObject(req, "isLibrary", 0);
    cJSON_AddBoolToObject(req, "user-initiated", 1);
    char* printed = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    std::string postBody = printed ? printed : "";
    if (printed) cJSON_free(printed);

    std::string resp;
    curl.setOptStr(CURLOPT_URL, "https://play.itunes.apple.com/WebObjects/MZPlay.woa/wa/acquireWebPlaybackLicense");
    curl.setOptPtr(CURLOPT_WRITEFUNCTION, (void*)&writeCallback);
    curl.setOptPtr(CURLOPT_WRITEDATA, &resp);
    curl.setOptInt(CURLOPT_TIMEOUT_MS, 15000);
    curl.setOptStr(CURLOPT_POSTFIELDS, postBody.c_str());
    curl.setOptInt(CURLOPT_POST, 1);
    curl.setOptInt(CURLOPT_POSTFIELDSIZE, (int)postBody.size());

    CurlSlist headers;
    headers.append(strfmt("Authorization: Bearer %s", devToken.c_str()).c_str());
    headers.append(strfmt("X-Apple-Music-User-Token: %s", musicToken.c_str()).c_str());
    headers.append("Content-Type: application/json");
    curl.setOptPtr(CURLOPT_HTTPHEADER, headers.list);

    if (!curl.perform()) { LOG_WARN("license curl perform failed"); return false; }
    long lcode = curl.getResponseCode();
    LOG_DEBUG("license_response_received");
    if (lcode != 200) {
        LOG_WARN("license_http_status=%ld", lcode);
        return false;
    }

    cJSON* root = cJSON_Parse(resp.c_str());
    if (!root) { LOG_WARN("license_invalid_json"); return false; }

    bool ok = false;
    cJSON* errors = cJSON_GetObjectItemCaseSensitive(root, "errors");
    cJSON* license = cJSON_GetObjectItemCaseSensitive(root, "license");
    cJSON* renewAfter = cJSON_GetObjectItemCaseSensitive(root, "renew-after");
    if ((!errors || cJSON_GetArraySize(errors) == 0) && cJSON_IsString(license)) {
        outLicense = license->valuestring;
        outRenew = renewAfter ? (int)cJSON_GetNumberValue(renewAfter) : 0;
        ok = true;
    } else {
        LOG_WARN("license_missing_field");
    }
    cJSON_Delete(root);
    return ok;
}

/* ---- strfmt ---- */
std::string strfmt(const char* fmt, ...) {
    char buf[4096];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return std::string(buf);
}

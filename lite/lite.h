#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <mutex>
#include "auth_policy.h"
#include "auth_events.h"
#include "auth_interaction.h"
#include "network_config.h"

/* ---- JSON response helpers ---- */
struct LiteResponse {
    int code;
    std::string msg;
    std::string body; /* JSON body for data field, or empty */
};

/* ---- Token cache (persisted to disk) ---- */
struct TokenCache {
    std::string dev_token;
    std::string music_token;
    std::string storefront_id;
    std::string base_dir;
    bool loaded = false;

    void load();
    bool save();
    bool save(bool login_diagnostics);
};

extern TokenCache g_tokens;

/* ---- Minimal libcurl declarations ---- */
/* We dlopen libcurl.so at runtime to avoid compile-time header dependency. */
struct CurlHandle;
using CurlWriteCallback = size_t (*)(char*, size_t, size_t, void*);

struct CurlEasy {
    void* handle;
    bool ok;
    CurlEasy();
    ~CurlEasy();
    bool setOptInt(int opt, int val);
    bool setOptPtr(int opt, void* ptr);
    bool setOptStr(int opt, const char* str);
    bool perform();
    bool performGet(int timeout_ms);
    long getResponseCode();
private:
    int transfer();
    long infoLong(int field);
};

/* CURL option constants */
constexpr int CURLOPT_URL         = 10002;
constexpr int CURLOPT_WRITEFUNCTION = 20011;
constexpr int CURLOPT_WRITEDATA   = 10001;
constexpr int CURLOPT_HTTPHEADER  = 10023;
constexpr int CURLOPT_POSTFIELDS  = 10015;
constexpr int CURLOPT_POSTFIELDSIZE = 60;
constexpr int CURLOPT_USERAGENT   = 10018;
constexpr int CURLOPT_POST        = 47;
constexpr int CURLOPT_TIMEOUT_MS  = 155;
constexpr int CURLOPT_HTTPGET = 80;
constexpr int CURLOPT_SSLVERSION = 32;
constexpr int CURL_SSLVERSION_TLSv1_3 = 7;
constexpr int CURLE_SSL_CONNECT_ERROR = 35;
constexpr int CURLOPT_SSL_VERIFYPEER = 64;
constexpr int CURLOPT_SSL_VERIFYHOST = 81;
constexpr int CURLOPT_CAINFO = 10065;
constexpr int CURLOPT_FOLLOWLOCATION = 52;
constexpr int CURLOPT_ACCEPT_ENCODING = 10102;
constexpr int CURLINFO_RESPONSE_CODE = 0x200002;
constexpr int CURLINFO_REQUEST_SIZE = 0x20000c;
constexpr int CURLINFO_REDIRECT_COUNT = 0x200014;

struct CurlSlist {
    void* list;
    CurlSlist() : list(nullptr) {}
    ~CurlSlist();
    void append(const char* str);
};

/* ---- Apple API helpers ---- */
struct AppleApi {
    static std::string getDevToken();
    static std::string getLyrics(const std::string& adamId,
                                  const std::string& region,
                                  const std::string& language,
                                  bool syllable,
                                  const std::string& script,
                                  const std::string& devToken,
                                  const std::string& musicToken);
    static std::string getWebPlayback(const std::string& adamId,
                                       const std::string& devToken,
                                       const std::string& musicToken);
    static bool getLicense(const std::string& adamId,
                            const std::string& challenge,
                            const std::string& uri,
                            const std::string& devToken,
                            const std::string& musicToken,
                            const std::string& drmType,
                            std::string& outLicense,
                            int& outRenew);
};

/* ---- sprintf-style safe string builder ---- */
std::string strfmt(const char* fmt, ...);

/* ---- Android library interaction (lite_android.cpp) ---- */
struct shared_ptr;
extern struct shared_ptr g_reqCtx;
extern bool g_ssl_verify_disabled;
extern bool g_code_from_file;

void install_hooks();
struct shared_ptr init_ctx();
bool login(struct shared_ptr ctx);
bool login(struct shared_ptr ctx, uint64_t downstream_attempt_id);
AuthOutcome last_auth_outcome();
void set_device_info(const char* device_info);
void set_base_dir(const char* dir);
void set_credentials(const char* user, const char* pass);
void set_verification_code_provider(bool (*provider)(std::string&));
enum class M3u8Source { Playback, Download };
enum class M3u8Outcome {
    NotAttempted, Success, NoResponse, SdkError, AuthorizationDenied,
    NoResource, EmptyAddress, SdkException
};
struct M3u8Attempt {
    M3u8Source source = M3u8Source::Playback;
    M3u8Outcome outcome = M3u8Outcome::NotAttempted;
    int sdk_error_code = 0; // Playback or Store SDK code, depending on source
    long store_failure_type = 0;
};
struct M3u8Diagnostics {
    M3u8Attempt primary;
    M3u8Attempt fallback;
};
/* Offline accounts prefer the download path, online accounts prefer playback. */
std::string get_m3u8(const std::string& adamId, M3u8Diagnostics* diagnostics = nullptr);
struct M3u8PlaybackResult {
    std::string url;
    int authorization_status = 0; // 401 or 403 when explicitly reported by the SDK
};
M3u8PlaybackResult get_m3u8_playback(const std::string& adamId,
                                      M3u8Diagnostics* diagnostics = nullptr);
std::string get_key(const std::string& adamId, const std::string& uri,
                             uint8_t* ctx, uint8_t* state,
                             uint64_t* rcx, uint64_t* rax, uint64_t* rdx,
                             uint64_t* r9, uint64_t* rbp);
std::string get_storefront();
std::string get_music_token();
// AMDL's private sample transport calls these while serving /native/decrypt.
// Closing is idempotent; idle streams also expire after 120 seconds.
bool native_decrypt(const std::string& stream, const std::string& adam,
                    const std::string& uri, const std::string& input,
                    std::string& output);
void native_decrypt_close(const std::string& stream);
void native_decrypt_expire();
void native_decrypt_close_all();
std::string get_dev_token();
std::string fetch_dev_token();
void setup_services();
/* Login-only flow: fetch STOREFRONT_ID + MUSIC_TOKEN and persist them, then exit. */
bool cache_login_tokens();
/* Fetch STOREFRONT_ID/dev token/music token and persist STOREFRONT_ID + MUSIC_TOKEN,
 * without touching the shared g_tokens state (background refresh helper). */
bool refresh_tokens(std::string& out_storefront, std::string& out_dev_token, std::string& out_music_token);
extern void* FHinstance;

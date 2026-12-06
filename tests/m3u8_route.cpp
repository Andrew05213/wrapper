// Exercise Lite Main helpers without starting the service or contacting Apple.
#define main wrapper_lite_main
#include "../lite/lite_main.cpp"
#undef main
#include <cassert>
#include <stdexcept>

static int legacy_calls = 0;
static int playback_calls = 0;
static const char fixture_id[] = "12345789";
static const char fixture_url[] = "https://example.invalid/opaque?token=MEDIA_TOKEN_SECRET";
static const char fixture_exception[] = "RAW_SDK_EXCEPTION_SECRET";
static const char fixture_cookie[] = "SESSION_COOKIE_SECRET";
static const char fixture_header[] = "REQUEST_HEADER_SECRET";
static const char fixture_body[] = "REQUEST_BODY_SECRET";
static std::string legacy_url = fixture_url;
static M3u8PlaybackResult playback_fixture;
static M3u8Diagnostics legacy_diagnostics, playback_diagnostics;

std::string get_m3u8(const std::string& adamId, M3u8Diagnostics* diagnostics) {
    assert(adamId == fixture_id);
    ++legacy_calls;
    *diagnostics = legacy_diagnostics;
    return legacy_url;
}

M3u8PlaybackResult get_m3u8_playback(const std::string& adamId, M3u8Diagnostics* diagnostics) {
    assert(adamId == fixture_id);
    ++playback_calls;
    *diagnostics = playback_diagnostics;
    if (diagnostics->primary.outcome == M3u8Outcome::SdkException)
        throw std::runtime_error(fixture_exception);
    return playback_fixture;
}

static void check(const httplib::Params& params, int code, const char* msg, const char* expected_url = nullptr) {
    httplib::Request request;
    request.params = params;
    request.set_header("Cookie", fixture_cookie);
    request.set_header("Authorization", fixture_header);
    request.body = fixture_body;
    httplib::Response response;
    handle_m3u8(request, response);
    // httplib defaults a handled response with no explicit status to HTTP 200.
    assert(response.status == ((code == 401 || code == 403 || code == 500) ? code : -1));
    assert(response.get_header_value("Content-Type") == "application/json");
    cJSON* root = cJSON_Parse(response.body.c_str());
    assert(root);
    const auto* response_code = cJSON_GetObjectItemCaseSensitive(root, "code");
    assert(cJSON_IsNumber(response_code) && response_code->valueint == code);
    assert(std::string(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "msg"))) == msg);
    const auto* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (expected_url) {
        assert(cJSON_GetArraySize(root) == 3);
        assert(cJSON_IsObject(data));
        assert(cJSON_GetArraySize(data) == 2);
        assert(std::string(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(data, "adamId"))) == fixture_id);
        assert(std::string(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(data, "m3u8"))) == expected_url);
    } else {
        assert(!data && cJSON_GetArraySize(root) == 2);
        for (const char* sentinel : {fixture_id, fixture_url, fixture_cookie, fixture_header,
                                     fixture_body, fixture_exception})
            assert(response.body.find(sentinel) == std::string::npos);
    }
    cJSON_Delete(root);
}

static void check_login_cache_readback() {
    char directory[] = "/tmp/wrapper-cache-readback-XXXXXX";
    assert(mkdtemp(directory));
    const auto sf = std::string(directory) + "/STOREFRONT_ID";
    const auto dev = std::string(directory) + "/DEV_TOKEN";
    assert(read_login_token_file(dev, TokenStage::DeveloperTokenFile).empty());
    assert(replace_token_cache_file(sf, "000000", 6) == TokenFileResult::Ok);
    assert(read_login_token_file(sf, TokenStage::StorefrontFile).empty());
    const std::string us = "143441-1,29\r\n";
    assert(replace_token_cache_file(sf, us.data(), us.size()) == TokenFileResult::Ok);
    assert(read_login_token_file(sf, TokenStage::StorefrontFile) == "us");
    assert(remove(sf.c_str()) == 0 && rmdir(directory) == 0);
}

static void check_manifest_diagnostics() {
    char log_path[] = "/tmp/wrapper-m3u8-log-XXXXXX";
    const int fd = mkstemp(log_path);
    assert(fd >= 0 && close(fd) == 0);
    Logger::get().configure(LogLevel::Debug, log_path, 0);
    using O = M3u8Outcome;
    const httplib::Params legacy = {{"adamId", fixture_id}};
    const httplib::Params playback = {{"adamId", fixture_id}, {"source", "playback"}};

    legacy_diagnostics.primary.outcome = O::Success;
    check(legacy, 0, "SUCCESS", fixture_url);
    check({{"adamId", fixture_id}, {"source", "download"}}, 400, "invalid source");
    check({{"adamId", fixture_id}, {"source", ""}}, 400, "invalid source");
    check({{"adamId", fixture_id}, {"source", "playback"}, {"source", "download"}}, 400, "invalid source");
    check({{"source", "playback"}}, 400, "missing adamId");
    assert(legacy_calls == 1 && playback_calls == 0);

    legacy_diagnostics.primary.outcome = O::EmptyAddress;
    legacy_diagnostics.fallback.source = M3u8Source::Download;
    legacy_diagnostics.fallback.outcome = O::Success;
    check(legacy, 0, "SUCCESS", fixture_url);
    legacy_url.clear();
    legacy_diagnostics.fallback.outcome = O::EmptyAddress;
    check(legacy, 404, "failed to get m3u8");
    legacy_diagnostics.primary.outcome = O::SdkError;
    legacy_diagnostics.primary.sdk_error_code = 404;
    legacy_diagnostics.fallback.outcome = O::SdkError;
    legacy_diagnostics.fallback.sdk_error_code = 10;
    legacy_diagnostics.fallback.store_failure_type = -5000;
    check(legacy, 404, "failed to get m3u8");
    legacy_diagnostics.primary.outcome = O::AuthorizationDenied;
    legacy_diagnostics.primary.sdk_error_code = 403;
    legacy_diagnostics.fallback = {};
    check(legacy, 404, "failed to get m3u8");

    playback_diagnostics.primary.outcome = O::Success;
    playback_fixture.url = fixture_url;
    check(playback, 0, "SUCCESS", fixture_url);
    playback_fixture.url.clear();
    playback_diagnostics.primary.outcome = O::NoResponse;
    check(playback, 404, "failed to get m3u8");
    playback_diagnostics.primary.outcome = O::NoResource;
    check(playback, 404, "failed to get m3u8");
    for (int code : {401, 403}) {
        playback_diagnostics.primary.outcome = O::AuthorizationDenied;
        playback_diagnostics.primary.sdk_error_code = code;
        playback_fixture.authorization_status = code;
        check(playback, code, "playback authorization denied");
    }
    playback_diagnostics.primary.sdk_error_code = 0;
    playback_diagnostics.primary.outcome = O::SdkException;
    playback_fixture.authorization_status = 0;
    check(playback, 500, "internal error");
    assert(legacy_calls == 5 && playback_calls == 6);

    std::ifstream file(log_path);
    const std::string log((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    assert(remove(log_path) == 0);
    for (const char* sentinel : {fixture_id, fixture_url, "MEDIA_TOKEN_SECRET", fixture_cookie,
                                 fixture_header, fixture_body, fixture_exception, "httpStatus"})
        assert(log.find(sentinel) == std::string::npos);
    assert(log.find(R"(m3u8_lookup [{"path":"playback","outcome":"empty_address","fallback":false},{"path":"download","outcome":"success","fallback":true}])")
           != std::string::npos);
    assert(log.find(R"(m3u8_lookup [{"path":"playback","outcome":"empty_address","fallback":false},{"path":"download","outcome":"empty_address","fallback":true}])")
           != std::string::npos);
    assert(log.find(R"(m3u8_lookup [{"path":"playback","outcome":"sdk_error","fallback":false,"playbackErrorCode":404},{"path":"download","outcome":"sdk_error","fallback":true,"storeErrorCode":10,"storeFailureType":-5000}])")
           != std::string::npos);
    assert(log.find(R"(m3u8_lookup [{"path":"playback","outcome":"authorization_denied","fallback":false,"playbackErrorCode":403}])")
           != std::string::npos);
    for (const char* outcome : {"sdk_no_response", "no_resource", "sdk_exception"})
        assert(log.find(outcome) != std::string::npos);
    puts("M3U8 route: exact legacy JSON, playback status, per-path outcomes and log privacy passed");
}

int main() {
    check_manifest_diagnostics();
    Logger::get().configure(LogLevel::Error, "", 0);
    check_login_cache_readback();
    puts("Login cache readback: missing dev token, invalid and normalized storefront passed");
}

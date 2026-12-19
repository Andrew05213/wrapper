// Exercise the service's real cache, status and web-token code with a stalled
// Web fetch. No sockets, credentials or native request context are needed.
#define main wrapper_lite_main
#include "../lite/lite_main.cpp"
#undef main
#include <cassert>
#include <future>
#include <stdexcept>

TokenCache g_tokens;
static std::atomic<int> calls{0};
static std::promise<void> fetching, resume;
static bool fail = false;
static std::string result;

void TokenCache::load() {}
std::string get_music_token() { return ""; }
std::string get_storefront() { return ""; }
std::string AppleApi::getDevToken() {
    if (++calls == 1) {
        fetching.set_value();
        resume.get_future().wait();
    }
    if (fail) throw std::runtime_error("SENTINEL_exception");
    return result;
}

static void check_status(const std::string& regions) {
    httplib::Response response;
    handle_status(httplib::Request{}, response);
    assert(response.body == "{\"code\":0,\"msg\":\"SUCCESS\",\"data\":{\"regions\":" + regions + "}}");
}

int main() {
    char path[] = "/tmp/wrapper-web-log-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0 && close(fd) == 0);
    Logger::get().configure(LogLevel::Debug, path, 0);
    load_token_cache();
    check_status("[]");
    assert(!get_web_tokens().valid() && calls == 0);

    g_tokens.music_token = "SENTINEL_music";
    g_tokens.dev_token = "SENTINEL_native";
    g_tokens.storefront_id = "143441-1,29";
    load_token_cache();
    check_status("[\"us\"]");
    assert(calls == 0);

    result = "SENTINEL_web";
    auto first = std::async(std::launch::async, get_web_tokens);
    fetching.get_future().wait();
    auto second = std::async(std::launch::async, get_web_tokens);
    auto status = std::async(std::launch::async, [] {
        check_status("[\"us\"]");
        std::lock_guard<std::mutex> lock(g_tokens_mutex);
        g_tokens.music_token = "SENTINEL_updated";
    });
    assert(status.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    status.get();
    resume.set_value();
    for (auto* request : {&first, &second}) {
        WebTokens tokens = request->get();
        assert(tokens.dev_token == result && tokens.music_token == "SENTINEL_updated");
        assert(tokens.storefront_id == "us");
    }
    assert(calls == 1);

    // Daily refresh failure retains the previous web token. A failed first
    // fetch uses the native cache and observes the shorter retry interval.
    g_last_web_dev_attempt -= std::chrono::hours(25);
    fail = true;
    assert(get_web_tokens().dev_token == result && calls == 2);
    assert(get_web_tokens().dev_token == result && calls == 2);
    g_web_dev_token.clear();
    g_last_web_dev_attempt = {};
    fail = false;
    result.clear();
    assert(get_web_tokens().dev_token == "SENTINEL_native" && calls == 3);
    assert(get_web_tokens().dev_token == "SENTINEL_native" && calls == 3);
    g_last_web_dev_attempt -= std::chrono::seconds(61);
    result = "SENTINEL_retry";
    assert(get_web_tokens().dev_token == result && calls == 4);

    std::ifstream file(path);
    const std::string log((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    assert(remove(path) == 0);
    assert(log.find("web_token_fetch_ms=") != std::string::npos);
    assert(log.find("SENTINEL") == std::string::npos);
    puts("startup: local status, concurrent web refresh, fallback and log privacy passed");
}

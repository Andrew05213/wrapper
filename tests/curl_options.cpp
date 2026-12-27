#include "../lite/apple_api.cpp"
#include <cassert>
bool g_ssl_verify_disabled = false;

int main(int argc, char** argv) {
    assert(argc == 5 || argc == 6);
    // --debug changes verbosity only, including for the TLS 1.3 path.
    if (argv[1][0] == '1') Logger::get().configure(LogLevel::Debug, "", 0);
    assert(network_config::set_tls(argv[3]));
    const bool get = std::string(argv[4]) == "GET";
    if (argc == 6) assert(set_ca_bundle(argv[5]));
    CurlEasy curl;
    assert(curl.ok);
    assert(curl.setOptInt(CURLOPT_TIMEOUT_MS, 3000));
    const char body[4] = {'a', 0, 'b', 0};
    if (get) {
        assert(curl.setOptInt(CURLOPT_FOLLOWLOCATION, 1));
    } else {
        assert(curl.setOptInt(CURLOPT_POSTFIELDSIZE, 3));
        assert(curl.setOptStr(CURLOPT_POSTFIELDS, body));
    }
    assert(curl.setOptStr(CURLOPT_URL, argv[2]));
    assert(curl.setOptStr(10004, "")); // no proxy for this loopback fixture
    std::string response;
    assert(curl.setOptPtr(CURLOPT_WRITEFUNCTION, (void*)&writeCallback));
    assert(curl.setOptPtr(CURLOPT_WRITEDATA, &response));
    bool performed = get ? curl.performGet(3000) : curl.perform();
    printf("%d %ld %s\n", performed, curl.getResponseCode(), response.c_str());
}

// Host regression test: exercise real M3U8 code with owning library returns.
// Compile with -ffunction-sections -Wl,--gc-sections and Dobby's include path.
#include "../lite/playback.cpp"
#include <cassert>
#include <stdexcept>

struct shared_ptr g_reqCtx = {};
uint8_t leaseMgr[256] = {};
std::mutex g_playback_mutex;
int offlineFlag = 0;

extern "C" long NfcRKVnxuKZy04KWbdFu71Ou(void*, uint32_t, void*, void*, size_t) {
    assert(false); // M3U8 tests must never perform sample decryption.
    return 0;
}

enum class Fixture {
    Success, NoResponse, Error, NoItems, NoAsset, Empty, NullAddress, RunThrows, AssetsThrow, UrlThrows
};

static constexpr char download_url[] = "https://example.invalid/download?token=DOWNLOAD_SECRET";
static constexpr char playback_url[] = "https://example.invalid/playback?token=PLAYBACK_SECRET";
static constexpr char exception_secret[] = "SDK_EXCEPTION_SECRET";
static int live = 0, requests = 0, strings = 0;
static Fixture download_fixture = Fixture::Success, playback_fixture = Fixture::Success;
static std::string lookups;
static int playback_error = 0;
static int store_error = 10;
static long store_failure_type = -5000;

static void assert_released() {
    assert(live == 0 && requests == 0 && strings == 0);
}

struct resource { int refs = 1; resource() { ++live; } ~resource() { --live; } };
static struct shared_ptr owned() {
    auto* p = new resource;
    return {p, p};
}
static struct std_vector vector_of_one() {
    auto* p = static_cast<struct shared_ptr*>(::operator new(sizeof(struct shared_ptr)));
    *p = owned();
    return {p, p + 1, p + 1};
}
static union std_string* output_string(void* output, Fixture fixture, const char* url) {
    auto* out = static_cast<union std_string*>(output);
    if (fixture == Fixture::UrlThrows) throw std::runtime_error(exception_secret);
    if (fixture == Fixture::NullAddress) {
        out->mark = 1; // Long string layout with a null data pointer.
    } else {
        // An owning empty string still supplies a non-null data pointer.
        auto* text = strdup(fixture == Fixture::Empty ? "" : url);
        assert(text);
        *out = new_std_string(text);
        ++strings;
    }
    return out;
}
extern "C" void _ZNSt6__ndk119__shared_weak_count16__release_sharedEv(void* p) {
    auto* r = static_cast<resource*>(p);
    if (--r->refs == 0) delete r;
}
extern "C" void _ZNSt6__ndk112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED2Ev(union std_string* p) {
    if ((p->mark & 1) && p->data) {
        free(const_cast<char*>(p->data));
        --strings;
    }
}
extern "C" void* _ZN17storeservicescore15PurchaseRequestC2ERKNSt6__ndk110shared_ptrINS_14RequestContextEEE(void* p, struct shared_ptr*) {
    assert_released(); // Empty and successful SDK returns must be released before another lookup.
    ++requests;
    *static_cast<struct shared_ptr*>(p) = owned();
    return p;
}
extern "C" void _ZN17storeservicescore15PurchaseRequestD2Ev(void* p) {
    --requests;
    _ZNSt6__ndk119__shared_weak_count16__release_sharedEv(static_cast<struct shared_ptr*>(p)->ctrl_blk);
}
extern "C" void* _ZN17storeservicescore15PurchaseRequest23setProcessDialogActionsEb(void* p, int) { return p; }
extern "C" void* _ZN17storeservicescore15PurchaseRequest12setURLBagKeyERKNSt6__ndk112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEE(void* p, union std_string* key) {
    assert(strcmp(std_string_data(key), "subDownload") == 0);
    return p;
}
extern "C" void* _ZN17storeservicescore15PurchaseRequest16setBuyParametersERKNSt6__ndk112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEE(void* p, union std_string* params) {
    assert(strcmp(std_string_data(params), "salableAdamId=123&price=0&pricingParameters=SUBS&productType=S") == 0);
    return p;
}
extern "C" void* _ZN17storeservicescore15PurchaseRequest3runEv(void* p) {
    lookups += 'D';
    if (download_fixture == Fixture::RunThrows) throw std::runtime_error(exception_secret);
    return p;
}
extern "C" struct shared_ptr* _ZNK17storeservicescore15PurchaseRequest8responseEv(void* p) {
    return download_fixture == Fixture::NoResponse ? nullptr : static_cast<struct shared_ptr*>(p);
}
extern "C" struct shared_ptr* _ZN17storeservicescore16PurchaseResponse5errorEv(void*) {
    static struct shared_ptr error = {};
    error.obj = download_fixture == Fixture::Error ? &error : nullptr;
    return &error;
}
extern "C" const int* _ZNK17storeservicescore19StoreErrorCondition9errorCodeEv(void*) { return &store_error; }
extern "C" const long* _ZNK17storeservicescore19StoreErrorCondition17externalErrorCodeEv(void*) { return &store_failure_type; }
extern "C" struct std_vector _ZNK17storeservicescore16PurchaseResponse5itemsEv(void*) {
    return download_fixture == Fixture::NoItems ? std_vector{} : vector_of_one();
}
extern "C" struct std_vector _ZNK17storeservicescore12PurchaseItem6assetsEv(void*) {
    if (download_fixture == Fixture::AssetsThrow) throw std::runtime_error(exception_secret);
    return download_fixture == Fixture::NoAsset ? std_vector{} : vector_of_one();
}
extern "C" union std_string* _ZNK17storeservicescore13PurchaseAsset3URLEv(void* out, void*) {
    return output_string(out, download_fixture, download_url);
}
extern "C" struct shared_ptr* _ZN22SVPlaybackLeaseManager12requestAssetERKmRKNSt6__ndk16vectorINS2_12basic_stringIcNS2_11char_traitsIcEENS2_9allocatorIcEEEENS7_IS9_EEEERKb(
    void* output, void*, unsigned long* adam, struct std_vector* formats, uint8_t*) {
    assert_released();
    auto* out = static_cast<struct shared_ptr*>(output);
    lookups += 'P';
    assert(*adam == 123);
    assert(static_cast<char*>(formats->end) - static_cast<char*>(formats->begin) == sizeof(union std_string));
    assert(strcmp(std_string_data(static_cast<union std_string*>(formats->begin)), "HLS") == 0);
    if (playback_fixture == Fixture::RunThrows) throw std::runtime_error(exception_secret);
    if (playback_fixture != Fixture::NoResponse) *out = owned();
    return out;
}
extern "C" uint8_t _ZNK23SVPlaybackAssetResponse13hasValidAssetEv(void*) {
    return playback_fixture != Fixture::Error && playback_fixture != Fixture::NoItems;
}
extern "C" const int* _ZNK23SVPlaybackAssetResponse9errorCodeEv(void*) { return &playback_error; }
extern "C" struct shared_ptr* _ZNK23SVPlaybackAssetResponse13playbackAssetEv(void*) {
    static struct shared_ptr borrowed = {&borrowed, nullptr};
    return playback_fixture == Fixture::NoAsset ? nullptr : &borrowed;
}
extern "C" union std_string* _ZNK17storeservicescore13PlaybackAsset9URLStringEv(void* out, uint8_t*) {
    return output_string(out, playback_fixture, playback_url);
}

static void set_fixtures(Fixture play, Fixture download, int code = 0) {
    playback_fixture = play;
    download_fixture = download;
    playback_error = code;
    lookups.clear();
}

static void check_legacy(int offline, Fixture play, Fixture download, const char* calls,
                         const char* url, M3u8Outcome primary,
                         M3u8Outcome secondary = M3u8Outcome::NotAttempted, int playback_code = 0) {
    offlineFlag = offline;
    set_fixtures(play, download, playback_code);
    M3u8Diagnostics diagnostics;
    try {
        assert(get_m3u8("123", &diagnostics) == url);
        assert(primary != M3u8Outcome::SdkException && secondary != M3u8Outcome::SdkException);
    } catch (const std::runtime_error&) {
        assert(primary == M3u8Outcome::SdkException || secondary == M3u8Outcome::SdkException);
    }
    assert(lookups == calls);
    assert(diagnostics.primary.outcome == primary && diagnostics.fallback.outcome == secondary);
    assert(diagnostics.primary.source == (offline ? M3u8Source::Download : M3u8Source::Playback));
    if (secondary != M3u8Outcome::NotAttempted)
        assert(diagnostics.fallback.source != diagnostics.primary.source);
    for (const auto* attempt : {&diagnostics.primary, &diagnostics.fallback}) {
        if (attempt->source == M3u8Source::Download && attempt->outcome == M3u8Outcome::SdkError) {
            assert(attempt->sdk_error_code == store_error);
            assert(attempt->store_failure_type == store_failure_type);
        } else if (attempt->outcome == M3u8Outcome::SdkError ||
                   attempt->outcome == M3u8Outcome::AuthorizationDenied) {
            assert(attempt->sdk_error_code == playback_code);
            assert(attempt->store_failure_type == 0);
        }
    }
    assert_released();
}

int main() {
    using F = Fixture;
    using O = M3u8Outcome;
    struct Case { F fixture; O outcome; };
    const Case cases[] = {
        {F::Success, O::Success}, {F::NoResponse, O::NoResponse}, {F::Error, O::SdkError},
        {F::NoItems, O::NoResource}, {F::NoAsset, O::NoResource},
        {F::Empty, O::EmptyAddress}, {F::NullAddress, O::EmptyAddress},
        {F::RunThrows, O::SdkException}, {F::UrlThrows, O::SdkException}
    };
    for (int iteration = 0; iteration < 1000; ++iteration) {
        for (const auto& test : cases) {
            const int code = test.fixture == F::Error ? 404 : 0;
            const bool fallback = test.outcome != O::Success && test.outcome != O::SdkException;
            const auto secondary = fallback ? O::Success : O::NotAttempted;
            check_legacy(0, test.fixture, F::Success, fallback ? "PD" : "P",
                         test.outcome == O::Success ? playback_url : download_url, test.outcome,
                         secondary, code);
            check_legacy(1, F::Success, test.fixture, fallback ? "DP" : "D",
                         test.outcome == O::Success ? download_url : playback_url, test.outcome, secondary);
        }
    }

    check_legacy(0, F::Empty, F::Empty, "PD", "", O::EmptyAddress, O::EmptyAddress);
    check_legacy(1, F::Empty, F::Empty, "DP", "", O::EmptyAddress, O::EmptyAddress);
    check_legacy(0, F::NoAsset, F::NoItems, "PD", "", O::NoResource, O::NoResource);
    check_legacy(1, F::Success, F::AssetsThrow, "D", "", O::SdkException);
    check_legacy(0, F::Empty, F::UrlThrows, "PD", "", O::EmptyAddress, O::SdkException);
    check_legacy(1, F::UrlThrows, F::Empty, "DP", "", O::EmptyAddress, O::SdkException);
    for (int code : {401, 403}) {
        check_legacy(0, F::Error, F::Success, "P", "", O::AuthorizationDenied, O::NotAttempted, code);
        check_legacy(1, F::Error, F::Empty, "DP", "", O::EmptyAddress, O::AuthorizationDenied, code);
    }

    for (int offline : {0, 1}) {
        offlineFlag = offline;
        M3u8Diagnostics diagnostics;
        for (const auto& test : cases) {
            const int code = test.fixture == F::Error ? 404 : 0;
            set_fixtures(test.fixture, F::Success, code);
            try {
                auto result = get_m3u8_playback("123", &diagnostics);
                assert(result.url == (test.outcome == O::Success ? playback_url : ""));
                assert(!result.authorization_status);
                assert(test.outcome != O::SdkException);
            } catch (const std::runtime_error&) {
                assert(test.outcome == O::SdkException);
            }
            assert(lookups == "P" && diagnostics.primary.outcome == test.outcome);
            assert(diagnostics.primary.source == M3u8Source::Playback);
            assert(diagnostics.fallback.outcome == O::NotAttempted);
            assert_released();
        }
        for (int code : {401, 403}) {
            set_fixtures(F::Error, F::Success, code);
            auto result = get_m3u8_playback("123", &diagnostics);
            assert(result.url.empty() && result.authorization_status == code);
            assert(diagnostics.primary.outcome == O::AuthorizationDenied && lookups == "P");
            assert(diagnostics.fallback.outcome == O::NotAttempted);
            assert_released();
        }
    }
    puts("M3U8 ownership (18000 repeated requests), empty-address fallback, SDK errors and denial passed");
}

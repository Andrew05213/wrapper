// Synthetic prompts are test-only. The production provider never accepts an
// Apple password or code. It hands authorization to the installed SDK.
#include "provider.h"
#include "auth_interaction_internal.h"
#include <jni.h>
#include <memory>
#include <utility>

namespace {
using namespace amdl;
using Submit = AuthInteractionSubmitResult;
using Step = AuthInteractionResult;
constexpr uint64_t Owner = 0x100000003ULL;
std::atomic_bool cancelled{false};

struct Run {
    int scenario;
    std::atomic_int prompts{0};
    std::atomic_bool ok{true};
    explicit Run(int scenario) : scenario(scenario) {}

    void answer(const AuthInteractionRequest& request) {
        ++prompts;
        if (request.protocol_version != 1 || request.downstream_attempt_id != Owner ||
            !request.request_id || !request.attempt_id || request.buttons.empty()) {
            ok = false;
            cancel_auth_interaction(request.attempt_id);
            return;
        }
        if (scenario == 1) return; // timeout
        AuthInteractionResponse response;
        response.attempt_id = request.attempt_id;
        response.request_id = request.request_id;
        response.disposition = AuthInteractionDisposition::Submit;
        response.button_id = request.buttons.front().id;
        if (scenario == 2) response.button_id = request.buttons.back().id;
        for (const auto& field : request.fields) {
            AuthInteractionValue value;
            value.field_id = field.id;
            if (field.type == AuthInteractionFieldType::Account)
                value.value = scenario == 3 ? "+15550101010" : "ACCOUNT_SENTINEL@example.invalid";
            else if (field.type == AuthInteractionFieldType::Secret)
                value.value = " ACCOUNT_SENTINEL_password ! ";
            else value.value = scenario == 4 ? "654321" : "123456";
            response.values.push_back(std::move(value));
        }
        auto forged = response;
        ++forged.attempt_id;
        if (submit_auth_interaction_response(forged) != Submit::WrongRequest) ok = false;
        forged = response;
        ++forged.request_id;
        if (submit_auth_interaction_response(forged) != Submit::WrongRequest) ok = false;
        forged = response;
        forged.button_id = 0;
        if (submit_auth_interaction_response(forged) != Submit::InvalidResponse) ok = false;
        if (submit_auth_interaction_response(response) != Submit::Accepted ||
            submit_auth_interaction_response(response) != Submit::AlreadyAnswered) ok = false;
    }
};
} // namespace

#define TEST(name) Java_dev_amdl_wrapper_AccountInstrumentation_##name
extern "C" JNIEXPORT void JNICALL TEST(cancelCall)(JNIEnv*, jclass) {
    cancelled = true;
    cancel_auth_interaction(current_auth_interaction_attempt());
}

extern "C" JNIEXPORT jint JNICALL TEST(challenge)(JNIEnv*, jclass) {
    AuthInteractionRequest prompt;
    prompt.kind = AuthInteractionKind::Credentials;
    prompt.title = "ACCOUNT_SENTINEL 登录";
    prompt.fields = {{auth_interaction_item_id(), AuthInteractionFieldType::Account, "Account", true, 1, 512},
                     {auth_interaction_item_id(), AuthInteractionFieldType::Secret, "Password"}};
    prompt.buttons = {{auth_interaction_item_id(), "Continue", AuthInteractionButtonRole::Submit}};
    AuthInteractionResponse answer;
    if (auth_interaction_ask(std::move(prompt), answer) != Step::Answered ||
        answer.values.size() != 2 ||
        (answer.values[0].value != "ACCOUNT_SENTINEL@example.invalid" &&
         answer.values[0].value != "+15550101010") ||
        answer.values[1].value != " ACCOUNT_SENTINEL_password ! ") return -1;
    AuthInteractionRequest code;
    code.kind = AuthInteractionKind::VerificationCode;
    code.title = "ACCOUNT_SENTINEL 验证码";
    code.fields = {{auth_interaction_item_id(), AuthInteractionFieldType::VerificationCode,
                    "Code", true, 6, 6, true}};
    code.buttons = {{auth_interaction_item_id(), "Verify", AuthInteractionButtonRole::Submit}};
    if (auth_interaction_ask(std::move(code), answer) != Step::Answered || answer.values.size() != 1)
        return -1;
    return answer.values[0].value == "123456" ? 1 : 0;
}

extern "C" JNIEXPORT jint JNICALL TEST(runAccount)(JNIEnv* env, jclass, jstring path,
        jint action, jint scenario, jint prompts, jint membership, jboolean second) {
    const char* raw = env->GetStringUTFChars(path, nullptr);
    if (!raw) return -1;
    std::string dir(raw);
    env->ReleaseStringUTFChars(path, raw);
    auto run = std::make_shared<Run>(scenario);
    cancelled = scenario == 5;
    if (!set_auth_interaction_handler([run](AuthInteractionRequest q) { run->answer(q); },
                                      scenario == 1 ? 100 : 5000)) return -2;
    Session session;
    session.developer = session.user = "ACCOUNT_SENTINEL_stale";
    session.membership = Membership::Active;
    Result result = account(static_cast<Action>(action), dir, Owner, cancelled, session);
    set_auth_interaction_handler({});
    if (current_auth_interaction_attempt() || !run->ok || run->prompts != prompts) return -3;
    if (result == Result::Authorized) {
        if (static_cast<int>(session.membership) != membership ||
            session.developer != "ACCOUNT_SENTINEL_developer" ||
            session.user != (second ? "ACCOUNT_SENTINEL_second" : "ACCOUNT_SENTINEL_first")) return -4;
    } else if (!session.developer.empty() || !session.user.empty() ||
               session.membership != Membership::Unknown) return -5;
    return static_cast<int>(result);
}

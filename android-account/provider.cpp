// Link this file into the same JNI library as the host's AuthInteraction v1 runtime.
#include "provider.h"
#include "auth_interaction_internal.h"
#include <jni.h>
#include <limits>
#include <mutex>
#include <utility>

namespace {
using namespace amdl;
using Step = AuthInteractionResult;
constexpr jsize MaxToken = 16384;

// The registration holds one global reference. Only an attached Java worker
// may enter account(). No lock spans a call into Java or the v1 handler.
std::mutex gate;
JavaVM* vm = nullptr;
jobject provider = nullptr;
jlong sequence = 0;

struct Operation {
    const std::atomic_bool& cancelled;
    const bool login;
    jlong id = 0;
    uint64_t attempt = 0;
    Session staged;
    Operation(const std::atomic_bool& flag, bool login) : cancelled(flag), login(login) {}
    ~Operation();
};
Operation* active = nullptr;

Operation::~Operation() {
    if (attempt) auth_interaction_end_attempt(attempt);
    std::lock_guard<std::mutex> lock(gate);
    if (active == this) active = nullptr;
}

Result failed(Step reason) {
    switch (reason) {
        case Step::TimedOut: return Result::Timeout;
        case Step::Cancelled: return Result::Cancelled;
        case Step::Unsupported: return Result::Unsupported;
        case Step::Unavailable:
        case Step::NotHandled: return Result::Unavailable;
        default: return Result::Failed;
    }
}

Result confirm(Operation& op, uint64_t owner) {
    op.attempt = auth_interaction_begin_attempt(owner);
    if (!op.attempt) return Result::Unavailable;
    if (op.cancelled) return Result::Cancelled;
    AuthInteractionRequest q;
    q.kind = AuthInteractionKind::AccountChoice;
    q.title = "Apple Music";
    q.message = "Continue to Apple Music to authorize access to your library?";
    const auto proceed = auth_interaction_item_id();
    q.buttons = {{proceed, "Continue", AuthInteractionButtonRole::Choice},
                 {auth_interaction_item_id(), "Cancel", AuthInteractionButtonRole::Cancel}};
    AuthInteractionResponse answer;
    Step step = auth_interaction_ask(std::move(q), answer);
    if (step != Step::Answered) return failed(step);
    return answer.button_id == proceed ? Result::Authorized : Result::Cancelled;
}

bool readToken(JNIEnv* env, jbyteArray input, std::string& out) {
    if (!input) return false;
    const jsize size = env->GetArrayLength(input);
    if (size <= 0 || size > MaxToken) return false;
    out.resize(size);
    env->GetByteArrayRegion(input, 0, size, reinterpret_cast<jbyte*>(out.data()));
    if (env->ExceptionCheck()) return false;
    for (unsigned char c : out) if (c < 33 || c > 126) return false;
    return true;
}

bool exception(JNIEnv* env) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionClear(); // Never print platform exceptions or callback data.
    return true;
}

Result execute(JNIEnv* env, Operation& op, Action action, const std::string& dir, uint64_t owner) {
    const auto type = env->GetObjectClass(provider);
    if (exception(env) || !type) return Result::Unavailable;
    auto method = env->GetMethodID(type, "execute", "(ILjava/lang/String;J)I");
    if (exception(env) || !method) return Result::Unavailable;
    if (action == Action::Login) {
        auto ready = env->GetMethodID(type, "canLogin", "()Z");
        if (exception(env) || !ready) return Result::Unavailable;
        auto available = env->CallBooleanMethod(provider, ready);
        if (exception(env) || !available) return Result::Unavailable;
        auto result = confirm(op, owner);
        if (result != Result::Authorized) return result;
    }
    if (op.cancelled) return Result::Cancelled;
    auto path = env->NewStringUTF(dir.c_str());
    if (exception(env) || !path) return Result::Failed;
    const jint code = env->CallIntMethod(provider, method, static_cast<jint>(action), path, op.id);
    if (exception(env) || code < 0 || code > static_cast<int>(Result::Unsupported)) return Result::Failed;
    return static_cast<Result>(code);
}
} // namespace

#define BRIDGE(name) Java_dev_amdl_wrapper_AccountProvider_##name
extern "C" JNIEXPORT jboolean JNICALL BRIDGE(bind)(JNIEnv* env, jobject self) {
    std::lock_guard<std::mutex> lock(gate);
    if (provider) return env->IsSameObject(self, provider);
    if (env->GetJavaVM(&vm) != JNI_OK) return false;
    provider = env->NewGlobalRef(self);
    return provider != nullptr;
}

extern "C" JNIEXPORT jboolean JNICALL BRIDGE(release)(JNIEnv* env, jobject self) {
    std::lock_guard<std::mutex> lock(gate);
    if (!provider) return true;
    if (active || !env->IsSameObject(self, provider)) return false;
    env->DeleteGlobalRef(provider);
    provider = nullptr;
    return true;
}

extern "C" JNIEXPORT jboolean JNICALL BRIDGE(stopped)(JNIEnv*, jclass, jlong id) {
    std::lock_guard<std::mutex> lock(gate);
    return !active || active->id != id || active->cancelled ||
        (active->login && auth_interaction_status() != Step::NotHandled);
}

// Validate and copy before persisting. Only the initiating synchronous call
// publishes this candidate, and only if the vault operation also succeeds.
extern "C" JNIEXPORT jboolean JNICALL BRIDGE(stage)(JNIEnv* env, jclass, jlong id,
        jbyteArray developer, jbyteArray user, jint membership) {
    try {
        Session values;
        if (membership < 0 || membership > 2 ||
            !readToken(env, developer, values.developer) || !readToken(env, user, values.user)) return false;
        std::lock_guard<std::mutex> lock(gate);
        if (!active || active->id != id || active->cancelled || !active->staged.user.empty()) return false;
        active->staged.developer.swap(values.developer);
        active->staged.user.swap(values.user);
        active->staged.membership = static_cast<Membership>(membership);
        return true;
    } catch (...) { return false; }
}

namespace amdl {
Result account(Action action, const std::string& dir, uint64_t owner,
               const std::atomic_bool& cancelled, Session& session) {
    auth_interaction_wipe(session.developer);
    auth_interaction_wipe(session.user);
    session.membership = Membership::Unknown;
    if (cancelled) return Result::Cancelled;
    if (!owner || dir.empty() || dir.size() > 4096 || dir.find('\0') != std::string::npos ||
        (action != Action::Login && action != Action::Restore && action != Action::Logout))
        return Result::Failed;

    Operation op(cancelled, action == Action::Login);
    JNIEnv* env = nullptr;
    {
        std::lock_guard<std::mutex> lock(gate);
        if (active || !provider || sequence == std::numeric_limits<jlong>::max() ||
            vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK)
            return Result::Unavailable;
        op.id = ++sequence;
        active = &op;
    }
    if (env->PushLocalFrame(12) < 0) {
        exception(env);
        return Result::Failed;
    }
    Result result = Result::Failed;
    try {
        result = execute(env, op, action, dir, owner);
    } catch (...) { exception(env); }
    env->PopLocalFrame(nullptr);
    if (op.attempt) {
        Step end = auth_interaction_end_attempt(std::exchange(op.attempt, 0));
        if (end != Step::NotHandled) return failed(end);
    }
    if (cancelled) return Result::Cancelled;
    if (result != Result::Authorized) return result;
    if (action == Action::Logout || op.staged.user.empty() || op.staged.developer.empty())
        return Result::Failed;
    session.membership = op.staged.membership;
    session.developer.swap(op.staged.developer);
    session.user.swap(op.staged.user);
    return Result::Authorized;
}
} // namespace amdl

#pragma once
// Standalone build contract. When embedding provider.cpp include the host's
// matching header instead. This directory contains no JNI bridge or runtime.
#include "auth_interaction.h"
#include <atomic>
#include <string>

namespace amdl {
enum class Action { Login = 1, Restore = 2, Logout = 3 };
enum class Result {
    Unavailable = 0, Authorized = 1, SignedOut = 2, Denied = 3,
    Failed = 4, Cancelled = 5, Timeout = 6, Unsupported = 7
};
enum class Membership { Unknown = 0, Active = 1, Inactive = 2 };
struct Session {
    Membership membership = Membership::Unknown;
    std::string developer, user;
    Session() = default;
    Session(const Session&) = delete;
    ~Session() { auth_interaction_wipe(developer); auth_interaction_wipe(user); }
};

Result account(Action action, const std::string& privateDir, uint64_t owner,
               const std::atomic_bool& cancelled, Session& session);
}

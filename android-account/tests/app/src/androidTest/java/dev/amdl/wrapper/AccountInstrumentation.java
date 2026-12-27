package dev.amdl.wrapper;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Intent;
import android.os.Bundle;
import android.os.Process;
import dev.amdl.wrapper.AccountProvider.Access;
import dev.amdl.wrapper.AccountProvider.Answer;
import dev.amdl.wrapper.AccountProvider.Membership;
import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.KeyStore;
import java.util.concurrent.atomic.AtomicBoolean;

/** This APK has no network permission and never contains the MusicKit SDK. */
public final class AccountInstrumentation extends Instrumentation {
    private static final int LOGIN = 1, RESTORE = 2, LOGOUT = 3;
    private static final int UNAVAILABLE = 0, AUTHORIZED = 1, SIGNED_OUT = 2, DENIED = 3,
            FAILED = 4, CANCELLED = 5, TIMEOUT = 6;
    private static final String FIRST = "ACCOUNT_SENTINEL_first", SECOND = "ACCOUNT_SENTINEL_second";
    private static native int runAccount(String dir, int action, int scenario, int prompts,
                                         int membership, boolean second);
    private static native int challenge();
    private static native void cancelCall();

    private String dir;
    private AccountProvider instance;
    private boolean resume;
    private volatile boolean second, noDeveloper, offline, cancelVerification;
    private volatile Access access = Access.Valid;
    private volatile Membership entitlement;
    private volatile Answer late;
    private volatile int scenario;
    private final AtomicBoolean invalid = new AtomicBoolean();

    private final AccountProvider.Authorizer authorizer = new AccountProvider.Authorizer() {
        @Override public void start(String developer, Answer answer) {
            if (instance.release()) invalid.set(true);
            if (scenario == 6 || scenario == 7) {
                late = answer;
                if (scenario == 6) cancelCall();
                return;
            }
            if (scenario == 8) throw new IllegalArgumentException("ACCOUNT_SENTINEL_exception");
            int step = challenge();
            if (step < 0) { answer.failed(); return; }
            if (step == 0) { answer.denied(); return; }
            if (!answer.authorized(second ? SECOND : FIRST) || answer.authorized(SECOND))
                invalid.set(true);
        }
        @Override public void stop(Answer answer) {
            if (answer.pending()) invalid.set(true);
        }
    };

    private AccountProvider provider(int timeout) {
        return new AccountProvider(getTargetContext(),
                () -> noDeveloper ? null : "ACCOUNT_SENTINEL_developer", authorizer,
                (dev, user) -> entitlement, (dev, user) -> {
                    if (offline) throw new IOException("ACCOUNT_SENTINEL_offline");
                    if (cancelVerification) cancelCall();
                    return access;
                }, timeout);
    }

    @Override public void onCreate(Bundle arguments) {
        super.onCreate(arguments);
        resume = arguments != null && "restore".equals(arguments.getString("phase"));
        start();
    }

    @Override public void onStart() {
        Bundle result = new Bundle();
        int code = Activity.RESULT_CANCELED;
        try {
            System.loadLibrary("account_test");
            check(Process.myUid() >= 10000 && Process.myUid() < 20000);
            dir = Files.createDirectories(getTargetContext().getNoBackupFilesDir().toPath()
                    .resolve("account")).toString();
            if (resume) afterRestart(); else tests();
            runOnMainSync(() -> {});
            check(!invalid.get());
            code = Activity.RESULT_OK;
            result.putString("result", "ACCOUNT_CHECKS_PASSED");
        } catch (Throwable error) {
            result.putString("result", "ACCOUNT_CHECKS_FAILED");
            for (StackTraceElement frame : error.getStackTrace()) {
                if (frame.getClassName().startsWith("dev.amdl.wrapper.") && !frame.getMethodName().equals("check")) {
                    result.putInt("line", frame.getLineNumber());
                    break;
                }
            }
        }
        finish(code, result);
    }

    private static void check(boolean condition) {
        if (!condition) throw new AssertionError("offline check");
    }

    private void run(int action, int scenario, int prompts, int expected) {
        this.scenario = scenario;
        int member = entitlement == null ? 0 : entitlement.ordinal();
        check(runAccount(dir, action, scenario, prompts, member, second) == expected);
        check(!invalid.get());
    }

    private void afterRestart() {
        second = true;
        instance = provider(5000);
        check(instance.bind());
        run(RESTORE, 0, 0, AUTHORIZED);
        run(LOGOUT, 0, 0, SIGNED_OUT);
        run(LOGOUT, 0, 0, SIGNED_OUT);
        run(RESTORE, 0, 0, SIGNED_OUT);
        check(instance.release());
    }

    public static final class Host extends Activity {}

    public static final class Consent extends Activity {
        @Override protected void onCreate(Bundle state) {
            super.onCreate(state);
            setResult(RESULT_OK, new Intent().putExtra("test", FIRST));
            finish();
        }
    }

    private void activityResult() {
        Activity host = startActivitySync(new Intent(getTargetContext(), Host.class)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        try {
            ActivityAuthorizer route = new ActivityAuthorizer(host) {
                @Override protected Request create(String developer) {
                    return new Request() {
                        @Override public Intent intent() {
                            return new Intent(host, Consent.class);
                        }
                        @Override public void receive(Intent data, AccountProvider.Answer answer) {
                            answer.authorized(data.getStringExtra("test"));
                        }
                    };
                }
            };
            instance = new AccountProvider(getTargetContext(), () -> "ACCOUNT_SENTINEL_developer",
                    route, null, (dev, user) -> Access.Valid, 15000);
            check(instance.bind());
            run(LOGIN, 0, 1, AUTHORIZED);
            check(instance.release());
        } finally {
            runOnMainSync(host::finish);
        }
    }

    private void tests() throws Exception {
        VaultChecks.run(getTargetContext());
        check(Storefront.classify(401, null) == Access.NotReady);
        check(Storefront.classify(403, null) == Access.Denied);
        for (int status : new int[]{302, 429, 500}) check(Storefront.classify(status, null) == Access.Failed);
        check(Storefront.classify(200, new ByteArrayInputStream(new byte[65537])) == Access.Failed);
        check(Storefront.classify(200, new ByteArrayInputStream("{}".getBytes())) == Access.Failed);
        String stores = "{\"data\":[{\"type\":\"storefronts\",\"id\":\"us\"}]}";
        check(Storefront.classify(200, new ByteArrayInputStream(
                stores.getBytes(StandardCharsets.UTF_8))) == Access.Valid);
        run(LOGIN, 0, 0, UNAVAILABLE);
        instance = new AccountProvider(getTargetContext(), null, null, null);
        check(instance.bind());
        run(LOGIN, 0, 0, UNAVAILABLE);
        check(instance.release());
        instance = provider(5000);
        check(instance.bind() && instance.bind() && !provider(5000).bind());
        run(RESTORE, 0, 0, SIGNED_OUT);
        run(LOGIN, 1, 1, TIMEOUT);
        run(LOGIN, 2, 1, CANCELLED);
        run(LOGIN, 5, 0, CANCELLED);
        run(LOGIN, 4, 3, DENIED);
        run(LOGIN, 8, 1, FAILED);
        run(RESTORE, 0, 0, SIGNED_OUT);
        check(instance.release());
        activityResult();
        instance = provider(5000);
        check(instance.bind());
        KeyStore keys = KeyStore.getInstance("AndroidKeyStore");
        keys.load(null);
        keys.deleteEntry(SessionVault.ALIAS);
        run(RESTORE, 0, 0, SIGNED_OUT);
        run(LOGIN, 0, 3, AUTHORIZED);
        for (Membership state : Membership.values()) {
            entitlement = state;
            run(RESTORE, 0, 0, AUTHORIZED);
        }
        entitlement = null;
        offline = true;
        run(RESTORE, 0, 0, FAILED);
        offline = false;
        noDeveloper = true;
        run(RESTORE, 0, 0, UNAVAILABLE);
        noDeveloper = false;
        access = Access.Denied;
        run(RESTORE, 0, 0, DENIED);
        access = Access.Valid;
        run(RESTORE, 0, 0, AUTHORIZED);
        second = true;
        cancelVerification = true;
        run(LOGIN, 0, 3, CANCELLED);
        cancelVerification = false;
        run(LOGIN, 6, 1, CANCELLED);
        check(!late.authorized(SECOND));
        check(instance.release() && instance.release());
        instance = provider(500);
        check(instance.bind());
        run(LOGIN, 7, 1, TIMEOUT);
        check(!late.authorized(SECOND));
        check(instance.release());
        instance = provider(5000);
        check(instance.bind());
        second = false;
        run(RESTORE, 0, 0, AUTHORIZED);
        second = true;
        run(LOGIN, 3, 3, AUTHORIZED);
        check(!late.authorized(FIRST));
        run(RESTORE, 0, 0, AUTHORIZED);
        check(instance.release());
    }
}

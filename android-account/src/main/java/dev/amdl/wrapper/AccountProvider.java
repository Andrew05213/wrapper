package dev.amdl.wrapper;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.concurrent.*;
import java.util.function.BooleanSupplier;

/** Bind once after loading the host JNI library. Use the host's IO worker for account(). */
public final class AccountProvider {
    private static final int UNAVAILABLE = 0, AUTHORIZED = 1, SIGNED_OUT = 2, DENIED = 3,
            FAILED = 4, CANCELLED = 5, TIMEOUT = 6;
    private static final int LOGIN = 1, RESTORE = 2, LOGOUT = 3;
    private static final int NETWORK_MS = 15000;

    public enum Membership { Unknown, Active, Inactive }

    /** Obtain a fresh token from the application's trusted signing service. */
    public interface DeveloperTokens { String get() throws IOException; }

    /** Only implement this if there is independent explicit evidence for this user. */
    public interface Entitlements {
        Membership lookup(String developer, String user) throws IOException;
    }

    /** Both methods run on the main thread. Never collect the Apple ID password here. */
    public interface Authorizer {
        void start(String developer, Answer answer);
        void stop(Answer answer);
    }

    private static final class Grant {
        final int code;
        final String user;
        Grant(int code, String user) { this.code = code; this.user = user; }
    }

    /** One capability per authorization. A retired activity result cannot answer a new call. */
    public static final class Answer {
        private final CompletableFuture<Grant> result = new CompletableFuture<>();
        private final long operation, deadline;
        private Answer(long operation, long deadline) {
            this.operation = operation;
            this.deadline = deadline;
        }
        public boolean pending() {
            return !result.isDone() && SystemClock.elapsedRealtime() < deadline && !stopped(operation);
        }
        private boolean complete(int code, String user) {
            return pending() && result.complete(new Grant(code, user));
        }
        public boolean authorized(String user) {
            return valid(user) ? complete(AUTHORIZED, user) : failed();
        }
        public boolean denied() { return complete(DENIED, null); }
        public boolean cancelled() { return complete(CANCELLED, null); }
        public boolean unavailable() { return complete(UNAVAILABLE, null); }
        public boolean failed() { return complete(FAILED, null); }
    }

    enum Access { Valid, Denied, NotReady, Failed }
    interface Verification { Access verify(String developer, String user) throws IOException; }

    private final Context app;
    private final DeveloperTokens tokens;
    private final Authorizer ui;
    private final Entitlements entitlements;
    private final Verification verification;
    private final int interactionMs;
    private final Handler main = new Handler(Looper.getMainLooper());
    // Do not allow an uncooperative token supplier to exhaust app threads.
    private static final ExecutorService network = new ThreadPoolExecutor(
            0, 2, 10, TimeUnit.SECONDS, new SynchronousQueue<>());

    public AccountProvider(Context context, DeveloperTokens tokens, Authorizer ui,
                           Entitlements entitlements) {
        this(context, tokens, ui, entitlements, Storefront::verify, 120000);
    }

    AccountProvider(Context context, DeveloperTokens tokens, Authorizer ui,
                    Entitlements entitlements, Verification verification, int interactionMs) {
        app = context.getApplicationContext();
        this.tokens = tokens;
        this.ui = ui;
        this.entitlements = entitlements;
        this.verification = verification;
        this.interactionMs = interactionMs;
    }

    /** Rebinding this instance is idempotent. Release refuses an in-flight operation. */
    public native boolean bind();
    public native boolean release();
    private static native boolean stopped(long operation);
    private static native boolean stage(long operation, byte[] developer, byte[] user, int membership);
    private boolean canLogin() {
        return tokens != null && ui != null && Looper.myLooper() != Looper.getMainLooper();
    }

    private static boolean valid(String value) {
        if (value == null || value.isEmpty() || value.length() > 16384) return false;
        for (int i = 0; i < value.length(); i++)
            if (value.charAt(i) < 33 || value.charAt(i) > 126) return false;
        return true;
    }

    private static <T> T await(Future<T> future, long id, long deadline)
            throws TimeoutException, InterruptedException, ExecutionException {
        try {
            for (;;) {
                if (stopped(id)) throw new CancellationException();
                long left = deadline - SystemClock.elapsedRealtime();
                if (left <= 0) throw new TimeoutException();
                try {
                    T value = future.get(Math.min(left, 50), TimeUnit.MILLISECONDS);
                    if (stopped(id)) throw new CancellationException();
                    if (SystemClock.elapsedRealtime() >= deadline) throw new TimeoutException();
                    return value;
                } catch (TimeoutException tick) {
                    // Poll cancellation without retaining any native pointer.
                }
            }
        } finally {
            future.cancel(true);
        }
    }

    private static <T> T request(long id, Callable<T> work)
            throws InterruptedException, TimeoutException, ExecutionException {
        if (stopped(id)) throw new CancellationException();
        return await(network.submit(work), id, SystemClock.elapsedRealtime() + NETWORK_MS);
    }

    private Grant authorize(long id, String developer)
            throws InterruptedException, TimeoutException, ExecutionException {
        Answer answer = new Answer(id, SystemClock.elapsedRealtime() + interactionMs);
        Runnable launch = () -> {
            if (!answer.pending()) return;
            try { ui.start(developer, answer); }
            catch (LinkageError missing) { answer.unavailable(); }
            catch (RuntimeException error) { answer.failed(); }
        };
        if (!main.post(launch)) return new Grant(UNAVAILABLE, null);
        try {
            return await(answer.result, id, answer.deadline);
        } finally {
            // A host may keep the callback object after delivering the result.
            answer.result.obtrudeValue(new Grant(CANCELLED, null));
            main.removeCallbacks(launch);
            main.post(() -> {
                try { ui.stop(answer); }
                catch (RuntimeException | LinkageError ignored) {}
            });
        }
    }

    private Membership membership(long id, String developer, String user)
            throws InterruptedException {
        if (entitlements != null) {
            try {
                Membership value = request(id, () -> entitlements.lookup(developer, user));
                if (value != null) return value;
            } catch (ExecutionException | TimeoutException | RejectedExecutionException ignored) {}
        }
        return Membership.Unknown;
    }

    // JNI calls only on the synchronous account worker. Network/UI callbacks
    // have no references to the vault and cannot commit an answer themselves.
    private int execute(int action, String dir, long id) {
        if (Looper.myLooper() == Looper.getMainLooper()) return UNAVAILABLE;
        BooleanSupplier cancelled = () -> stopped(id);
        byte[] user = null, developer = null;
        try {
            SessionVault vault = new SessionVault(app, dir);
            if (cancelled.getAsBoolean()) return CANCELLED;
            if (action == LOGOUT) {
                vault.clear();
                return SIGNED_OUT;
            }
            if (action == RESTORE) {
                user = vault.read();
                if (user == null) return SIGNED_OUT;
            }
            if (tokens == null) return UNAVAILABLE;
            String dev = request(id, tokens::get);
            if (!valid(dev)) return UNAVAILABLE;
            if (action == LOGIN) {
                Grant grant = authorize(id, dev);
                if (grant.code != AUTHORIZED) return grant.code;
                user = grant.user.getBytes(StandardCharsets.US_ASCII);
            }
            String music = new String(user, StandardCharsets.US_ASCII);
            if (!valid(music)) return action == RESTORE ? SIGNED_OUT : FAILED;
            Access access = request(id, () -> verification.verify(dev, music));
            switch (access) {
                case Valid: break;
                case Denied: return DENIED;
                case NotReady: return UNAVAILABLE;
                default: return FAILED;
            }
            Membership status = membership(id, dev, music);
            if (cancelled.getAsBoolean()) return CANCELLED;
            developer = dev.getBytes(StandardCharsets.US_ASCII);
            if (!stage(id, developer, user, status.ordinal()))
                return cancelled.getAsBoolean() ? CANCELLED : FAILED;
            if (action == LOGIN) vault.replace(user, cancelled);
            return AUTHORIZED;
        } catch (SessionVault.Invalid invalid) {
            return SIGNED_OUT;
        } catch (TimeoutException timeout) {
            return TIMEOUT;
        } catch (CancellationException cancelledCall) {
            return CANCELLED;
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
            return CANCELLED;
        } catch (RejectedExecutionException | LinkageError unavailable) {
            return UNAVAILABLE;
        } catch (Exception failure) {
            return FAILED;
        } finally {
            if (user != null) Arrays.fill(user, (byte) 0);
            if (developer != null) Arrays.fill(developer, (byte) 0);
        }
    }
}

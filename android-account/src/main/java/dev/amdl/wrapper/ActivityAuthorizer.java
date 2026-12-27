package dev.amdl.wrapper;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.os.Bundle;
import android.view.WindowManager;
import java.lang.ref.WeakReference;
import java.util.UUID;

/**
 * A private, non-AndroidX Activity consumes the SDK result directly. A late
 * result must never reach an ActivityResultRegistry's saved pending results.
 * All methods and callbacks run on the main thread.
 */
public abstract class ActivityAuthorizer implements AccountProvider.Authorizer {
    private static final String ID = "dev.amdl.wrapper.operation";
    private static Flight current;
    private WeakReference<Activity> host;

    protected ActivityAuthorizer(Activity activity) { attach(activity); }

    /** Call from onCreate, also when the host is recreated. */
    public final void attach(Activity activity) { host = new WeakReference<>(activity); }

    protected interface Request {
        Intent intent();
        void receive(Intent data, AccountProvider.Answer answer);
    }

    protected abstract Request create(String developer);

    private static final class Flight {
        final String id = UUID.randomUUID().toString();
        final AccountProvider.Answer answer;
        final Request request;
        WeakReference<ResultActivity> receiver;
        Flight(AccountProvider.Answer answer, Request request) {
            this.answer = answer;
            this.request = request;
        }
    }

    @Override public final void start(String developer, AccountProvider.Answer answer) {
        if (!answer.pending()) return;
        if (current != null && !current.answer.pending()) stop(current.answer);
        Activity activity = host.get();
        if (current != null || activity == null || activity.isFinishing() || activity.isDestroyed()) {
            answer.unavailable();
            return;
        }
        try {
            current = new Flight(answer, create(developer));
            // Only a fresh correlation ID crosses this internal Activity boundary.
            activity.startActivity(new Intent(activity, ResultActivity.class).putExtra(ID, current.id));
        } catch (ActivityNotFoundException | SecurityException | LinkageError unavailable) {
            stop(answer);
            answer.unavailable();
        } catch (RuntimeException error) {
            stop(answer);
            answer.failed();
        }
    }

    @Override public final void stop(AccountProvider.Answer answer) {
        Flight flight = current;
        if (flight == null || flight.answer != answer) return;
        current = null;
        ResultActivity receiver = flight.receiver == null ? null : flight.receiver.get();
        if (receiver != null) receiver.finish();
    }

    /** Register with exported=false. Never forward this result to another Activity. */
    public static final class ResultActivity extends Activity {
        private static final int REQUEST = 1;
        private Flight flight;

        @Override protected void onCreate(Bundle state) {
            super.onCreate(state);
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
            if (current == null || !current.id.equals(getIntent().getStringExtra(ID)) ||
                    !current.answer.pending()) {
                finish();
                return;
            }
            flight = current;
            boolean firstLaunch = flight.receiver == null;
            flight.receiver = new WeakReference<>(this);
            if (!firstLaunch) return;
            try {
                Intent intent = flight.request.intent();
                if (intent == null) {
                    flight.answer.unavailable();
                    finish();
                    return;
                }
                startActivityForResult(intent, REQUEST);
            } catch (ActivityNotFoundException | SecurityException | LinkageError unavailable) {
                flight.answer.unavailable();
                finish();
            } catch (RuntimeException error) {
                flight.answer.failed();
                finish();
            }
        }

        @Override protected void onActivityResult(int request, int result, Intent data) {
            if (request != REQUEST || flight == null || current != flight ||
                    flight.receiver.get() != this || !flight.answer.pending()) return;
            try {
                if (result == RESULT_CANCELED) flight.answer.cancelled();
                else if (result == RESULT_OK && data != null) flight.request.receive(data, flight.answer);
                else flight.answer.failed();
            } catch (LinkageError unavailable) {
                flight.answer.unavailable();
            } catch (RuntimeException invalid) {
                flight.answer.failed();
            } finally {
                finish();
            }
        }

        @Override protected void onDestroy() {
            if (flight != null && current == flight && flight.receiver.get() == this &&
                    !isChangingConfigurations()) {
                flight.answer.cancelled();
                current = null;
            }
            flight = null;
            super.onDestroy();
        }
    }
}

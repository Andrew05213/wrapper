package dev.amdl.wrapper;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import com.apple.android.sdk.authentication.AuthenticationFactory;
import com.apple.android.sdk.authentication.AuthenticationManager;
import com.apple.android.sdk.authentication.TokenError;
import com.apple.android.sdk.authentication.TokenResult;

/** Optional source set. Compile against the developer's licensed authentication AAR. */
public final class MusicKitAuthorization extends ActivityAuthorizer {
    private final Context app;
    private final TokenError refusal;

    public MusicKitAuthorization(Activity activity) { this(activity, null); }

    /** Supply only a refusal explicitly documented by the installed SDK version. */
    public MusicKitAuthorization(Activity activity, TokenError refusal) {
        super(activity);
        app = activity.getApplicationContext();
        this.refusal = refusal;
    }

    @Override protected Request create(String developer) {
        AuthenticationManager manager = AuthenticationFactory.createAuthenticationManager(app);
        return new Request() {
            @Override public Intent intent() {
                return manager.createIntentBuilder(developer).build();
            }
            @Override public void receive(Intent data, AccountProvider.Answer answer) {
                TokenResult token = manager.handleTokenResult(data);
                if (token == null) answer.failed();
                else if (!token.isError()) answer.authorized(token.getMusicUserToken());
                else if (refusal != null && refusal.equals(token.getError())) answer.denied();
                else answer.failed();
            }
        };
    }
}

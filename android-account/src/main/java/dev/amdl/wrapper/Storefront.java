package dev.amdl.wrapper;

import dev.amdl.wrapper.AccountProvider.Access;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import javax.net.ssl.HttpsURLConnection;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/** Check the current authorization without inferring anything about paid entitlements. */
final class Storefront {
    static Access verify(String developer, String user) throws IOException {
        HttpsURLConnection connection = (HttpsURLConnection)
                new URL("https://api.music.apple.com/v1/me/storefront").openConnection();
        try {
            connection.setInstanceFollowRedirects(false);
            connection.setUseCaches(false);
            connection.setConnectTimeout(5000);
            connection.setReadTimeout(7000);
            connection.setRequestMethod("GET");
            connection.setRequestProperty("Authorization", "Bearer " + developer);
            connection.setRequestProperty("Music-User-Token", user);
            int status = connection.getResponseCode();
            if (status != 200) return classify(status, null);
            try (InputStream input = connection.getInputStream()) {
                return classify(status, input);
            }
        } finally {
            connection.disconnect();
        }
    }

    static Access classify(int status, InputStream input) throws IOException {
        // A bad developer token and a refused request are not proof of token expiry.
        if (status == 401) return Access.NotReady;
        if (status == 403) return Access.Denied;
        if (status != 200 || input == null) return Access.Failed;
        ByteArrayOutputStream data = new ByteArrayOutputStream();
        byte[] buffer = new byte[4096];
        for (int n; (n = input.read(buffer)) != -1;) {
            if (data.size() + n > 65536) return Access.Failed;
            data.write(buffer, 0, n);
        }
        try {
            JSONObject response = new JSONObject(data.toString(StandardCharsets.UTF_8.name()));
            JSONArray stores = response.getJSONArray("data");
            if (response.has("errors") || stores.length() != 1) return Access.Failed;
            JSONObject store = stores.getJSONObject(0);
            return "storefronts".equals(store.get("type")) && store.get("id") instanceof String &&
                    store.getString("id").matches("[a-z]{2}") ? Access.Valid : Access.Failed;
        } catch (JSONException invalid) {
            return Access.Failed;
        }
    }
}

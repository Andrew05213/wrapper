package dev.amdl.wrapper;

import android.content.Context;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.KeyStore;
import java.util.Arrays;
import java.util.concurrent.CancellationException;

/** Run only under the isolated instrumentation application's UID. */
public final class VaultChecks {
    private static void check(boolean ok) {
        if (!ok) throw new AssertionError("vault check");
    }

    private static void invalid(SessionVault vault) throws Exception {
        try {
            vault.read();
            throw new AssertionError("invalid grant accepted");
        } catch (SessionVault.Invalid expected) {
            // Malformed records and lost keys must never produce a live session.
        }
    }

    public static void run(Context context) throws Exception {
        String dir = Files.createDirectories(context.getNoBackupFilesDir().toPath()
                .resolve("account")).toString();
        try {
            new SessionVault(context, context.getCacheDir().getAbsolutePath());
            throw new AssertionError("invalid directory");
        } catch (java.io.IOException expected) {}

        SessionVault vault = new SessionVault(context, dir);
        Path home = context.getNoBackupFilesDir().toPath().resolve(SessionVault.NAME);
        Path record = home.resolve("grant"), staging = home.resolve("grant.tmp");
        byte[] a = "ACCOUNT_SENTINEL_VAULT".getBytes(StandardCharsets.US_ASCII);
        byte[] b = new byte[16384];
        Arrays.fill(b, (byte) 'b');
        KeyStore store = KeyStore.getInstance("AndroidKeyStore");
        store.load(null);
        vault.clear();
        try {
            check(vault.read() == null);
            vault.replace(a, () -> false);
            check(store.getKey(SessionVault.ALIAS, null).getEncoded() == null);
            byte[] sealed = Files.readAllBytes(record);
            check(!new String(sealed, StandardCharsets.ISO_8859_1)
                    .contains(new String(a, StandardCharsets.US_ASCII)));
            SessionVault reopened = new SessionVault(context, context.getFilesDir().getAbsolutePath());
            check(Arrays.equals(reopened.read(), a));
            reopened.replace(a, () -> false);
            check(!Arrays.equals(sealed, Files.readAllBytes(record)));
            try {
                vault.replace(b, () -> Files.exists(staging));
                throw new AssertionError("late cancellation");
            } catch (CancellationException expected) {}
            check(!Files.exists(staging) && Arrays.equals(reopened.read(), a));
            // Refuse a blocked staging path without truncating the last good record.
            Files.createDirectory(staging);
            Path blocker = Files.createFile(staging.resolve("busy"));
            try {
                vault.replace(b, () -> false);
                throw new AssertionError("staging failure");
            } catch (java.io.IOException expected) {
                check(Arrays.equals(reopened.read(), a));
            } finally {
                Files.delete(blocker);
                Files.delete(staging);
            }
            vault.replace(b, () -> false);
            check(Arrays.equals(reopened.read(), b));
            for (int length : new int[]{0, 16385}) {
                try {
                    vault.replace(new byte[length], () -> false);
                    throw new AssertionError("invalid length");
                } catch (IllegalArgumentException expected) {}
            }
            check(Arrays.equals(reopened.read(), b));
            byte[] corrupt = Files.readAllBytes(record);
            corrupt[corrupt.length - 1] ^= 1;
            Files.write(record, corrupt);
            invalid(reopened);
            Files.write(record, new byte[1]);
            invalid(vault);
            Files.write(record, new byte[17000]);
            invalid(vault);
            Files.write(record, sealed);
            store.deleteEntry(SessionVault.ALIAS);
            invalid(reopened);
            vault.replace(a, () -> false);
            sealed = Files.readAllBytes(record);
            Files.write(staging, sealed);
            reopened.clear();
            vault.clear();
            check(!Files.exists(staging) && !Files.exists(record) && vault.read() == null);
            check(!store.containsAlias(SessionVault.ALIAS));
            // Reintroducing an old encrypted record cannot undo logout.
            Files.write(record, sealed);
            invalid(vault);
        } finally {
            vault.clear();
            Arrays.fill(a, (byte) 0);
            Arrays.fill(b, (byte) 0);
        }
    }
}

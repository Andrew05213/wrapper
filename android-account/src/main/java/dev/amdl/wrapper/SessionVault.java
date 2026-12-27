package dev.amdl.wrapper;

import android.content.Context;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyPermanentlyInvalidatedException;
import android.security.keystore.KeyProperties;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.NoSuchFileException;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.security.GeneralSecurityException;
import java.security.KeyStore;
import java.util.concurrent.CancellationException;
import java.util.function.BooleanSupplier;
import javax.crypto.BadPaddingException;
import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;

/** One app-private Music User Token. The caller owns and clears plaintext arrays. */
final class SessionVault {
    static final String NAME = "dev.amdl.wrapper.account";
    static final String ALIAS = NAME + ".v1";
    private static final String KEYSTORE = "AndroidKeyStore";
    private static final int LIMIT = 16384, IV = 12, TAG = 16, HEADER = 1 + IV;
    private static final byte VERSION = 1;
    private final Path record, staging;

    /** A malformed record, lost key, or invalid authentication tag. */
    static final class Invalid extends Exception {
        private static final long serialVersionUID = 1L;
    }

    SessionVault(Context context, String privateDir) throws IOException {
        Path files = context.getFilesDir().toPath();
        Path noBackup = context.getNoBackupFilesDir().toPath();
        Path supplied = Paths.get(privateDir);
        if (!supplied.isAbsolute() || Files.isSymbolicLink(files) || Files.isSymbolicLink(noBackup))
            throw new IOException();
        Path actual = supplied.toRealPath();
        if (!Files.isDirectory(actual)
                || !(actual.startsWith(files.toRealPath()) || actual.startsWith(noBackup.toRealPath())))
            throw new IOException();

        // A different valid caller path must not resurrect a previous account after logout.
        Path home = Files.createDirectories(noBackup.resolve(NAME));
        if (!Files.isDirectory(home, LinkOption.NOFOLLOW_LINKS)) throw new IOException();
        record = home.resolve("grant");
        staging = home.resolve("grant.tmp");
    }

    private static KeyStore keyStore() throws IOException, GeneralSecurityException {
        KeyStore store = KeyStore.getInstance(KEYSTORE);
        store.load(null);
        return store;
    }

    private static SecretKey encryptionKey() throws IOException, GeneralSecurityException {
        SecretKey key = (SecretKey) keyStore().getKey(ALIAS, null);
        if (key != null) return key;
        KeyGenerator generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, KEYSTORE);
        generator.init(new KeyGenParameterSpec.Builder(ALIAS,
                KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
                .setKeySize(256)
                .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                .setRandomizedEncryptionRequired(true)
                .build());
        return generator.generateKey();
    }

    byte[] read() throws IOException, GeneralSecurityException, Invalid {
        synchronized (SessionVault.class) {
            byte[] sealed;
            try (FileChannel file = FileChannel.open(record, StandardOpenOption.READ,
                                                    LinkOption.NOFOLLOW_LINKS)) {
                long size = file.size();
                if (size <= HEADER + TAG || size > HEADER + TAG + LIMIT) throw new Invalid();
                sealed = new byte[(int) size];
                ByteBuffer buffer = ByteBuffer.wrap(sealed);
                while (buffer.hasRemaining()) {
                    if (file.read(buffer) < 0) throw new Invalid();
                }
            } catch (NoSuchFileException missing) {
                return null;
            }
            if (sealed[0] != VERSION) throw new Invalid();
            SecretKey key = (SecretKey) keyStore().getKey(ALIAS, null);
            if (key == null) throw new Invalid();
            try {
                Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
                cipher.init(Cipher.DECRYPT_MODE, key, new GCMParameterSpec(TAG * 8, sealed, 1, IV));
                cipher.updateAAD(sealed, 0, 1);
                return cipher.doFinal(sealed, HEADER, sealed.length - HEADER);
            } catch (BadPaddingException | KeyPermanentlyInvalidatedException invalid) {
                throw new Invalid();
            }
        }
    }

    void replace(byte[] data, BooleanSupplier cancelled) throws IOException, GeneralSecurityException {
        if (data.length == 0 || data.length > LIMIT) throw new IllegalArgumentException();
        synchronized (SessionVault.class) {
            if (cancelled.getAsBoolean()) throw new CancellationException();
            Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
            cipher.init(Cipher.ENCRYPT_MODE, encryptionKey()); // Keystore chooses a fresh IV.
            byte[] iv = cipher.getIV();
            if (iv.length != IV) throw new GeneralSecurityException();
            byte[] sealed = new byte[HEADER + TAG + data.length];
            sealed[0] = VERSION;
            System.arraycopy(iv, 0, sealed, 1, IV);
            cipher.updateAAD(sealed, 0, 1);
            if (cipher.doFinal(data, 0, data.length, sealed, HEADER) != data.length + TAG)
                throw new GeneralSecurityException();

            // A crash may leave a staging file. Only the committed record is ever read.
            Files.deleteIfExists(staging);
            boolean committed = false;
            try {
                try (FileChannel file = FileChannel.open(staging, StandardOpenOption.CREATE_NEW,
                                                        StandardOpenOption.WRITE)) {
                    ByteBuffer buffer = ByteBuffer.wrap(sealed);
                    while (buffer.hasRemaining()) file.write(buffer);
                    file.force(true);
                }
                if (cancelled.getAsBoolean()) throw new CancellationException();
                Files.move(staging, record, StandardCopyOption.ATOMIC_MOVE,
                           StandardCopyOption.REPLACE_EXISTING);
                committed = true;
            } finally {
                if (!committed) Files.deleteIfExists(staging);
            }
        }
    }

    void clear() throws IOException, GeneralSecurityException {
        synchronized (SessionVault.class) {
            try {
                Files.deleteIfExists(record);
                Files.deleteIfExists(staging);
            } finally {
                KeyStore store = keyStore();
                if (store.containsAlias(ALIAS)) store.deleteEntry(ALIAS);
            }
        }
    }
}

package io.github.zapiltar.kfprecomp;

import android.content.Context;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.HashSet;
import java.util.Set;
import java.util.zip.CRC32;
import java.util.zip.Inflater;
import java.util.zip.InflaterInputStream;

/**
 * Fills the game's shader storage before its first start, so the game compiles every known
 * pipeline while it starts rather than stalling the first time each effect is drawn.
 *
 * The recipe (assets/shader_recipe.bin, made by tools/shader_recipe.py) lists where each shader
 * is in the disc's global.str and which vertex fetch fields to fill in, plus the pipelines that
 * use them. The shaders come from the player's own disc. Records are added to the storage files
 * the SDK keeps (files/user/cache/shaders/shareable), next to whatever the game stored itself.
 */
final class ShaderPrep {
    private static final String TAG = "kfp";
    private static final String TITLE = "415607F2";
    private static final int PIPELINE_RECORD = 68;
    private static final String STAMP = ".recipe";

    private ShaderPrep() {}

    private static File storageDir(Context context) {
        return new File(context.getExternalFilesDir(null), "user/cache/shaders/shareable");
    }

    private static byte[] recipe(Context context) throws IOException {
        try (InputStream in = context.getAssets().open("shader_recipe.bin")) {
            return readAll(in, -1);
        }
    }

    private static String recipeId(byte[] recipe) {
        CRC32 crc = new CRC32();
        crc.update(recipe);
        return Long.toHexString(crc.getValue());
    }

    /** True when the storage has not had this APK's recipe added yet. */
    static boolean needed(Context context) {
        try {
            File stamp = new File(storageDir(context), STAMP);
            return !stamp.exists()
                    || !new String(Files.readAllBytes(stamp.toPath()), StandardCharsets.US_ASCII)
                            .startsWith(recipeId(recipe(context)));
        } catch (IOException e) {
            return true;
        }
    }

    /** Reads one of the recipe's sources, or returns null when it is missing or differs. */
    private static byte[] readSource(int kind, String name, int skip, int size, long crc,
            FileChannel disc, File image) throws IOException {
        byte[] data;
        if (kind == 0) {
            DiscReader reader = DiscReader.open(disc);
            DiscReader.Entry entry = reader == null ? null : reader.find(name);
            if (entry == null || entry.size <= skip) {
                return null;
            }
            try (InputStream in = new InflaterInputStream(
                    new ChannelInput(disc, entry.offset + skip, entry.size - skip), new Inflater(), 1 << 16)) {
                data = readAll(in, size);
            }
        } else if (kind == 1 && image != null && image.isFile()) {
            data = Files.readAllBytes(image.toPath());
        } else {
            return null;
        }
        if (data.length != size) {
            return null;
        }
        if (crc != 0) {
            CRC32 check = new CRC32();
            check.update(data);
            if (check.getValue() != crc) {
                return null;
            }
        }
        return data;
    }

    /**
     * Adds the recipe's shaders and pipelines to the storage. image is the decrypted executable
     * the build's codegen wrote, or null when there is none (its shaders are then left out).
     * Returns how many shaders were added, or -1 when the disc does not match the recipe.
     */
    static int prepare(Context context, FileChannel disc, File image) throws IOException {
        byte[] recipeBytes = recipe(context);
        ByteBuffer r = ByteBuffer.wrap(recipeBytes).order(ByteOrder.LITTLE_ENDIAN);
        byte[] magic = new byte[4];
        r.get(magic);
        if (!new String(magic, StandardCharsets.US_ASCII).equals("KFSR") || r.getInt() != 2) {
            throw new IOException("unknown shader recipe");
        }
        byte[] xshHeader = new byte[8];
        r.get(xshHeader);
        byte[] xpsoHeader = new byte[12];
        r.get(xpsoHeader);

        File dir = storageDir(context);
        if (!dir.isDirectory() && !dir.mkdirs()) {
            throw new IOException("cannot make " + dir);
        }
        File stamp = new File(dir, STAMP);
        String id = recipeId(recipeBytes);

        int sourceCount = r.getShort() & 0xFFFF;
        byte[][] sources = new byte[sourceCount][];
        boolean complete = true;
        for (int i = 0; i < sourceCount; i++) {
            int kind = r.get() & 0xFF;
            byte[] name = new byte[r.getShort() & 0xFFFF];
            r.get(name);
            int skip = r.getInt();
            int size = r.getInt();
            long crc = r.getInt() & 0xFFFFFFFFL;
            sources[i] = readSource(kind, new String(name, StandardCharsets.US_ASCII), skip, size,
                    crc, disc, image);
            if (sources[i] == null) {
                complete = false;
                Log.w(TAG, "shader recipe: " + new String(name, StandardCharsets.US_ASCII)
                        + " is missing or differs from the recipe's; its shaders are left out");
                if (kind == 0) {
                    // Another game or release: do not try again every start.
                    Files.write(stamp.toPath(), (id + "-none").getBytes(StandardCharsets.US_ASCII));
                    return -1;
                }
            }
        }

        // Shaders: header, then {u64 hash, u32 dword count | type << 31, microcode}.
        File xsh = new File(dir, TITLE + ".xsh");
        byte[] old = xsh.exists() ? Files.readAllBytes(xsh.toPath()) : new byte[0];
        boolean keep = old.length >= 8 && Arrays.equals(Arrays.copyOf(old, 8), xshHeader);
        Set<Long> have = new HashSet<>();
        int end = 8;
        if (keep) {
            ByteBuffer b = ByteBuffer.wrap(old).order(ByteOrder.LITTLE_ENDIAN);
            while (end + 12 <= old.length) {
                long hash = b.getLong(end);
                int bytes = (b.getInt(end + 8) & 0x7FFFFFFF) * 4;
                if (end + 12 + bytes > old.length) {
                    break;
                }
                have.add(hash);
                end += 12 + bytes;
            }
        }
        ByteArrayOutputStream add = new ByteArrayOutputStream();
        int count = r.getInt();
        int added = 0;
        int rejected = 0;
        ByteBuffer rec = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN);
        CRC32 check = new CRC32();
        for (int i = 0; i < count; i++) {
            long hash = r.getLong();
            int bits = r.getInt();
            int source = r.get() & 0xFF;
            int offset = r.getInt();
            long crc = r.getInt() & 0xFFFFFFFFL;
            int fixes = r.getShort() & 0xFFFF;
            int bytes = (bits & 0x7FFFFFFF) * 4;
            byte[] data = source < sources.length ? sources[source] : null;
            if (data == null || offset < 0 || offset + bytes > data.length) {
                r.position(r.position() + fixes * 6);
                continue;
            }
            ByteBuffer ucode = ByteBuffer.wrap(Arrays.copyOfRange(data, offset, offset + bytes))
                    .order(ByteOrder.BIG_ENDIAN);
            for (int f = 0; f < fixes; f++) {
                int dword = (r.getShort() & 0xFFFF) * 4;
                ucode.putInt(dword, ucode.getInt(dword) ^ r.getInt());
            }
            // The game stops reading its storage at a shader whose hash is wrong, losing the
            // rest, so only shaders that come out exactly as recorded go in.
            check.reset();
            check.update(ucode.array());
            if (check.getValue() != crc) {
                rejected++;
                continue;
            }
            if (have.add(hash)) {
                rec.clear();
                rec.putLong(hash).putInt(bits);
                add.write(rec.array());
                add.write(ucode.array());
                added++;
            }
        }
        writeMerged(xsh, keep ? Arrays.copyOf(old, end) : xshHeader, add.toByteArray());

        // Pipelines: header, then 68-byte records {u64 hash, u64 vertex shader, u64 its
        // modification, u64 pixel shader, ...}. Only those whose shaders are stored go in.
        File xpso = new File(dir, TITLE + ".fbo.vk.xpso");
        old = xpso.exists() ? Files.readAllBytes(xpso.toPath()) : new byte[0];
        keep = old.length >= 12 && Arrays.equals(Arrays.copyOf(old, 12), xpsoHeader);
        Set<Long> pipelinesHave = new HashSet<>();
        end = 12;
        if (keep) {
            ByteBuffer b = ByteBuffer.wrap(old).order(ByteOrder.LITTLE_ENDIAN);
            for (; end + PIPELINE_RECORD <= old.length; end += PIPELINE_RECORD) {
                pipelinesHave.add(b.getLong(end));
            }
        }
        add.reset();
        count = r.getInt();
        int pipelines = 0;
        byte[] record = new byte[PIPELINE_RECORD];
        for (int i = 0; i < count; i++) {
            r.get(record);
            ByteBuffer b = ByteBuffer.wrap(record).order(ByteOrder.LITTLE_ENDIAN);
            long pixel = b.getLong(24);
            if (have.contains(b.getLong(8)) && (pixel == 0 || have.contains(pixel))
                    && pipelinesHave.add(b.getLong(0))) {
                add.write(record);
                pipelines++;
            }
        }
        writeMerged(xpso, keep ? Arrays.copyOf(old, end) : xpsoHeader, add.toByteArray());

        // Without the image (a start, not a build), a later build still adds its shaders.
        Files.write(stamp.toPath(), (complete ? id : id + "-part").getBytes(StandardCharsets.US_ASCII));
        Log.i(TAG, "shader recipe: added " + added + " shaders and " + pipelines + " pipelines"
                + (rejected > 0 ? ", " + rejected + " did not match" : "")
                + (complete ? "" : " (some sources missing)"));
        return added;
    }

    /** Writes kept + added beside the file and renames it over, so a kill leaves no half file. */
    private static void writeMerged(File file, byte[] kept, byte[] added) throws IOException {
        File part = new File(file.getPath() + ".part");
        try (FileOutputStream out = new FileOutputStream(part)) {
            out.write(kept);
            out.write(added);
        }
        if (!part.renameTo(file)) {
            part.delete();
            throw new IOException("cannot replace " + file);
        }
    }

    private static byte[] readAll(InputStream in, int expected) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream(expected > 0 ? expected : 1 << 16);
        byte[] buf = new byte[1 << 16];
        for (int n; (n = in.read(buf)) > 0; ) {
            out.write(buf, 0, n);
        }
        return out.toByteArray();
    }

    /** Reads a range of a file channel as a stream. */
    private static final class ChannelInput extends InputStream {
        private final FileChannel mChannel;
        private long mPos;
        private final long mEnd;

        ChannelInput(FileChannel channel, long offset, long length) {
            mChannel = channel;
            mPos = offset;
            mEnd = offset + length;
        }

        @Override
        public int read() throws IOException {
            byte[] one = new byte[1];
            return read(one, 0, 1) == 1 ? one[0] & 0xFF : -1;
        }

        @Override
        public int read(byte[] b, int off, int len) throws IOException {
            if (mPos >= mEnd) {
                return -1;
            }
            int n = mChannel.read(ByteBuffer.wrap(b, off, (int) Math.min(len, mEnd - mPos)), mPos);
            if (n > 0) {
                mPos += n;
            }
            return n;
        }
    }
}

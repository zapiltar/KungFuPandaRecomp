package io.github.zapiltar.kfprecomp;

import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;

/**
 * Reads files out of an Xbox 360 game disc image (XGD2/XGD3, the GDFX/XDVDFS file system).
 * The build needs only default.xex from it; the game itself reads the image in place.
 */
final class DiscReader {
    static final int SECTOR = 0x800;
    /** Byte offsets of the game partition in the known disc layouts (as the SDK's gdfx.cpp). */
    private static final long[] PARTITIONS = {0x00000000L, 0x0000FB20L, 0x00020600L, 0x02080000L, 0x0FD90000L};
    private static final String MAGIC = "MICROSOFT*XBOX*MEDIA";

    private final FileChannel mDisc;
    private final long mPartition;
    private final long mRootSector;
    private final int mRootSize;

    private DiscReader(FileChannel disc, long partition, long rootSector, int rootSize) {
        mDisc = disc;
        mPartition = partition;
        mRootSector = rootSector;
        mRootSize = rootSize;
    }

    /** Returns a reader for the image, or null when it is not an Xbox 360 game disc. */
    static DiscReader open(FileChannel disc) throws IOException {
        ByteBuffer vd = ByteBuffer.allocate(28).order(ByteOrder.LITTLE_ENDIAN);
        for (long base : PARTITIONS) {
            vd.clear();
            if (disc.read(vd, base + 32L * SECTOR) != 28) {
                continue;
            }
            if (new String(vd.array(), 0, 20, StandardCharsets.US_ASCII).equals(MAGIC)) {
                long rootSector = vd.getInt(20) & 0xFFFFFFFFL;
                int rootSize = vd.getInt(24);
                return new DiscReader(disc, base, rootSector, rootSize);
            }
        }
        return null;
    }

    /** A file's place on the disc. */
    static final class Entry {
        final long offset;
        final long size;

        Entry(long offset, long size) {
            this.offset = offset;
            this.size = size;
        }
    }

    /** Finds a file in the root folder by name, ignoring case. */
    Entry find(String name) throws IOException {
        if (mRootSize <= 0 || mRootSize > 32 * 1024 * 1024) {
            return null;
        }
        ByteBuffer dir = ByteBuffer.allocate(mRootSize).order(ByteOrder.LITTLE_ENDIAN);
        mDisc.read(dir, mPartition + mRootSector * SECTOR);
        return walk(dir, 0, name, 0);
    }

    /** Walks the folder's binary tree of entries from the entry at offset (in bytes). */
    private Entry walk(ByteBuffer dir, int offset, String name, int depth) {
        if (offset < 0 || offset + 14 > dir.capacity() || depth > 64) {
            return null;
        }
        int left = dir.getShort(offset) & 0xFFFF;
        int right = dir.getShort(offset + 2) & 0xFFFF;
        if (left == 0xFFFF && right == 0xFFFF && (dir.getInt(offset + 4) == -1)) {
            return null;  // padding
        }
        long sector = dir.getInt(offset + 4) & 0xFFFFFFFFL;
        long size = dir.getInt(offset + 8) & 0xFFFFFFFFL;
        int nameLength = dir.get(offset + 13) & 0xFF;
        if (offset + 14 + nameLength > dir.capacity()) {
            return null;
        }
        String entryName = new String(dir.array(), offset + 14, nameLength, StandardCharsets.US_ASCII);
        if (entryName.equalsIgnoreCase(name)) {
            return new Entry(mPartition + sector * SECTOR, size);
        }
        Entry found = null;
        if (left != 0 && left != 0xFFFF) {
            found = walk(dir, left * 4, name, depth + 1);
        }
        if (found == null && right != 0 && right != 0xFFFF) {
            found = walk(dir, right * 4, name, depth + 1);
        }
        return found;
    }

    /** Copies a file out of the image. */
    void extract(Entry entry, java.io.File to) throws IOException {
        try (FileOutputStream out = new FileOutputStream(to)) {
            long done = 0;
            ByteBuffer buf = ByteBuffer.allocate(1 << 20);
            while (done < entry.size) {
                buf.clear();
                buf.limit((int) Math.min(buf.capacity(), entry.size - done));
                int n = mDisc.read(buf, entry.offset + done);
                if (n <= 0) {
                    throw new IOException("the disc image ends early");
                }
                out.write(buf.array(), 0, n);
                done += n;
            }
        }
    }
}

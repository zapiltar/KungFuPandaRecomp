package io.github.zapiltar.kfprecomp;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.os.ParcelFileDescriptor;

import java.io.BufferedInputStream;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Properties;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Builds the game library on the device from the player's own disc image:
 *
 *   1. the compiler (clang + lld) and C library headers are downloaded once into files/toolchain;
 *   2. default.xex is read out of the disc image into files/build/game;
 *   3. librexglue_cli.so (the ReXGlue recompiler, shipped in the APK) turns it into C++;
 *   4. clang compiles that against the SDK headers shipped in the APK (assets/kit.zip);
 *   5. lld links it with the runtime libraries in the APK into files/libkfpgame.so.
 *
 * Android runs no program from an app's data folder, so the downloaded compiler is started
 * through the system's dynamic linker (/system/bin/linker64 llvm clang++ ...).
 * Everything stays in the app's private folder; the work folder is removed afterwards.
 */
final class GameBuilder {
    interface Listener {
        void onProgress(String step, int done, int total);
    }

    static final String GAME_LIBRARY = "libkfpgame.so";
    private static final String API = "33";

    private final Context mContext;
    private final Listener mListener;
    private final File mFiles;
    private final File mToolchain;
    private final File mWork;
    private final File mKit;
    private final String mNativeDir;
    private final StringBuilder mLog = new StringBuilder();

    GameBuilder(Context context, Listener listener) {
        mContext = context;
        mListener = listener;
        mFiles = context.getFilesDir();
        mToolchain = new File(mFiles, "toolchain");
        mWork = new File(mFiles, "build");
        mKit = new File(mWork, "kit");
        mNativeDir = context.getApplicationInfo().nativeLibraryDir;
    }

    static File gameLibrary(Context context) {
        return new File(context.getFilesDir(), GAME_LIBRARY);
    }

    /** Which install of the app built the game: the build kit changes with every update. */
    private static File stampFile(Context context) {
        return new File(context.getFilesDir(), GAME_LIBRARY + ".stamp");
    }

    private static String installStamp(Context context) {
        try {
            return Long.toString(context.getPackageManager()
                    .getPackageInfo(context.getPackageName(), 0).lastUpdateTime);
        } catch (Exception e) {
            return "";
        }
    }

    /** True when the built game exists and this install of the app built it. */
    static boolean isGameCurrent(Context context) {
        File stamp = stampFile(context);
        if (!gameLibrary(context).exists() || !stamp.exists()) {
            return false;
        }
        try {
            String text = new String(java.nio.file.Files.readAllBytes(stamp.toPath()),
                    java.nio.charset.StandardCharsets.UTF_8).trim();
            return text.equals(installStamp(context));
        } catch (IOException e) {
            return false;
        }
    }

    String log() {
        return mLog.toString();
    }

    // ---- toolchain ------------------------------------------------------------------------

    private Properties toolchainInfo() throws IOException {
        Properties p = new Properties();
        try (InputStream in = mContext.getAssets().open("toolchain.properties")) {
            p.load(in);
        }
        return p;
    }

    private boolean hasBundledToolchain() {
        try (InputStream in = mContext.getAssets().open("toolchain.zip")) {
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    /** Unpacks the toolchain (bundled in the APK, or downloaded) when missing or outdated. */
    void ensureToolchain(String urlOverride) throws IOException {
        Properties info = toolchainInfo();
        String version = info.getProperty("version");
        File stamp = new File(mToolchain, "VERSION");
        if (stamp.exists() && version.equals(readText(stamp).trim())) {
            return;
        }
        deleteTree(mToolchain);
        if (urlOverride == null && hasBundledToolchain()) {
            // The APK carries the compiler: unpack it straight from there.
            unzip(mContext.getAssets().open("toolchain.zip"), mToolchain, "Unpacking the compiler");
            new File(mToolchain, "bin/llvm").setExecutable(true, true);
            writeText(stamp, version);
            return;
        }
        String url = urlOverride != null ? urlOverride : info.getProperty("url");
        File zip = new File(mFiles, "toolchain.zip.part");
        download(url, zip, Long.parseLong(info.getProperty("size", "0")));
        mListener.onProgress("Checking the compiler download", 0, 0);
        String sha = sha256(zip);
        if (!sha.equalsIgnoreCase(info.getProperty("sha256"))) {
            zip.delete();
            throw new IOException("the compiler download is damaged (checksum " + sha + ")");
        }
        unzip(new FileInputStream(zip), mToolchain, "Unpacking the compiler");
        zip.delete();
        new File(mToolchain, "bin/llvm").setExecutable(true, true);
        writeText(stamp, version);
    }

    private void download(String url, File to, long expected) throws IOException {
        HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
        c.setConnectTimeout(20000);
        c.setReadTimeout(60000);
        c.setInstanceFollowRedirects(true);
        if (c.getResponseCode() != 200) {
            throw new IOException("the compiler download failed (HTTP " + c.getResponseCode() + ")");
        }
        long total = c.getContentLengthLong() > 0 ? c.getContentLengthLong() : expected;
        try (InputStream in = new BufferedInputStream(c.getInputStream());
             OutputStream out = new FileOutputStream(to)) {
            byte[] buf = new byte[1 << 16];
            long done = 0;
            int n;
            long lastReport = 0;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
                done += n;
                if (done - lastReport > (1 << 20)) {
                    lastReport = done;
                    mListener.onProgress("Downloading the compiler", (int) (done >> 20), (int) (total >> 20));
                }
            }
        } finally {
            c.disconnect();
        }
    }

    // ---- the build ----------------------------------------------------------------------

    /** Builds files/libkfpgame.so from the disc image. */
    void build(ParcelFileDescriptor disc) throws IOException, InterruptedException {
        long start = System.nanoTime();
        deleteTree(mWork);
        File game = new File(mWork, "game");
        if (!game.mkdirs()) {
            throw new IOException("cannot make " + game);
        }

        mListener.onProgress("Reading default.xex from the disc", 0, 0);
        try (FileInputStream in = new FileInputStream(disc.getFileDescriptor())) {
            FileChannel ch = in.getChannel();
            DiscReader reader = DiscReader.open(ch);
            DiscReader.Entry xex = reader == null ? null : reader.find("default.xex");
            if (xex == null) {
                throw new IOException("default.xex is not on the disc image");
            }
            reader.extract(xex, new File(game, "default.xex"));
        }

        mListener.onProgress("Unpacking the SDK", 0, 0);
        unzip(mContext.getAssets().open("kit.zip"), mKit, null);
        copy(new File(mKit, "kfp_manifest.toml"), new File(mWork, "kfp_manifest.toml"));
        copyTree(new File(mKit, "src"), new File(mWork, "src"));

        mListener.onProgress("Recompiling the game code", 0, 0);
        run(Arrays.asList(mNativeDir + "/librexglue_cli.so", "codegen", "kfp_manifest.toml"), mWork, true);
        new File(game, "default.xex").delete();

        // The shaders the game is known to use, from this disc and the executable image codegen
        // wrote, so the game compiles them while it starts instead of stalling on new effects.
        mListener.onProgress("Preparing shaders", 0, 0);
        File image = new File(game, "default.image.bin");
        try (ParcelFileDescriptor copy = disc.dup();
                FileInputStream in = new FileInputStream(copy.getFileDescriptor())) {
            int shaders = ShaderPrep.prepare(mContext, in.getChannel(), image);
            mLog.append(shaders < 0 ? "shaders: this disc does not match the recipe\n"
                    : "shaders: added " + shaders + "\n");
        } finally {
            image.delete();
        }

        File gen = new File(mWork, "generated/default");
        List<String> sources = new ArrayList<>();
        String[] names = gen.list();
        if (names == null) {
            throw new IOException("the recompiler wrote no code");
        }
        Arrays.sort(names);
        for (String n : names) {
            if (n.endsWith(".cpp")) {
                sources.add("generated/default/" + n);
            }
        }
        sources.add("src/main.cpp");
        sources.add("src/kfp_hooks.cpp");
        sources.add("src/kfp_menu.cpp");

        File objs = new File(mWork, "obj");
        objs.mkdirs();
        mListener.onProgress("Compiling", 0, sources.size() + 1);
        File pch = new File(objs, "kfp_pch.h.pch");
        List<String> pchCmd = compileCommand();
        pchCmd.addAll(Arrays.asList("-x", "c++-header", "generated/default/kfp_pch.h", "-o", pch.getPath()));
        run(pchCmd, mWork, false);

        int jobs = Math.max(1, Math.min(8, Runtime.getRuntime().availableProcessors()));
        ExecutorService pool = Executors.newFixedThreadPool(jobs);
        AtomicInteger done = new AtomicInteger(1);
        List<Future<?>> results = new ArrayList<>();
        List<String> objects = new ArrayList<>();
        for (String src : sources) {
            String obj = new File(objs, new File(src).getName() + ".o").getPath();
            objects.add(obj);
            boolean usePch = src.startsWith("generated/default/kfp_recomp.");
            results.add(pool.submit(() -> {
                List<String> cmd = compileCommand();
                if (usePch) {
                    cmd.addAll(Arrays.asList("-include-pch", pch.getPath()));
                }
                cmd.addAll(Arrays.asList("-c", src, "-o", obj));
                run(cmd, mWork, false);
                mListener.onProgress("Compiling", done.incrementAndGet(), sources.size() + 1);
                return null;
            }));
        }
        pool.shutdown();
        try {
            for (Future<?> f : results) {
                f.get();
            }
        } catch (java.util.concurrent.ExecutionException e) {
            pool.shutdownNow();
            Throwable cause = e.getCause();
            throw cause instanceof IOException ? (IOException) cause : new IOException(cause);
        }

        mListener.onProgress("Linking", 0, 0);
        File out = new File(mFiles, GAME_LIBRARY + ".part");
        String sysLib = mToolchain + "/sysroot/usr/lib/aarch64-linux-android";
        String bionic = "/apex/com.android.runtime/lib64/bionic";
        List<String> link = new ArrayList<>(Arrays.asList(
                "ld.lld", "-shared", "-z", "max-page-size=16384", "--build-id=sha1",
                "--gc-sections", "--no-undefined", "-soname", GAME_LIBRARY, "-o", out.getPath(),
                "--hash-style=gnu", "-z", "relro", "-z", "now",
                sysLib + "/crtbegin_so.o"));
        link.addAll(objects);
        link.addAll(Arrays.asList(
                mKit + "/lib/librexxenos.a", mKit + "/lib/libxxhash.a",
                "-L" + mNativeDir,
                "-lrexxam", "-lrexxbdm", "-lrexapp", "-lrexkernel", "-lrexppc", "-lrexbase",
                "-lc++_shared",
                mToolchain + "/lib/clang/21/lib/linux/libclang_rt.builtins-aarch64-android.a",
                bionic + "/libm.so", bionic + "/libdl.so", bionic + "/libc.so",
                sysLib + "/crtend_so.o"));
        runLlvm(link, mWork);
        File target = gameLibrary(mContext);
        if (!out.renameTo(target)) {
            throw new IOException("cannot move the game library into place");
        }
        java.nio.file.Files.write(stampFile(mContext).toPath(),
                installStamp(mContext).getBytes(java.nio.charset.StandardCharsets.UTF_8));

        deleteTree(mWork);
        long seconds = (System.nanoTime() - start) / 1_000_000_000L;
        mLog.append("built in ").append(seconds).append(" s\n");
        mListener.onProgress("Built in " + seconds + " s", 1, 1);
    }

    private List<String> compileCommand() {
        String kit = mKit.getPath();
        return new ArrayList<>(Arrays.asList(
                "clang++", "--target=aarch64-none-linux-android" + API,
                "--sysroot=" + mToolchain + "/sysroot",
                "-resource-dir=" + mToolchain + "/lib/clang/21",
                "-DIMGUI_USER_CONFIG=\"rex/ui/imgui_config.h\"", "-DREX_PHYSICAL_OFFSET_IN_CODE=0",
                "-DANDROID", "-DNDEBUG",
                "-I" + mWork, "-I" + mWork + "/src", "-I" + mWork + "/generated/default",
                "-I" + kit + "/include/sdk", "-I" + kit + "/include/gen",
                "-I" + kit + "/include/imgui", "-I" + kit + "/include/simde",
                "-I" + kit + "/include/simde/simde",
                "-std=gnu++23", "-fPIC", "-O2", "-march=armv8.2-a",
                "-ffunction-sections", "-fdata-sections", "-funwind-tables",
                "-fstack-protector-strong", "-g0", "-w"));
    }

    /** Runs a tool of the downloaded multi-call llvm binary through the system's linker. */
    private void runLlvm(List<String> toolAndArgs, File dir) throws IOException, InterruptedException {
        List<String> cmd = new ArrayList<>();
        cmd.add("/system/bin/linker64");
        cmd.add(mToolchain + "/bin/llvm");
        cmd.addAll(toolAndArgs);
        exec(cmd, dir);
    }

    private void run(List<String> cmd, File dir, boolean direct) throws IOException {
        try {
            if (direct) {
                exec(cmd, dir);
            } else {
                runLlvm(cmd, dir);
            }
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            throw new IOException("the build was stopped");
        }
    }

    private void exec(List<String> cmd, File dir) throws IOException, InterruptedException {
        ProcessBuilder pb = new ProcessBuilder(cmd).directory(dir).redirectErrorStream(true);
        pb.environment().put("LD_LIBRARY_PATH", mNativeDir);
        pb.environment().put("TMPDIR", mContext.getCacheDir().getPath());
        // codegen also writes the decrypted image, for the shaders in it (ShaderPrep).
        pb.environment().put("REXGLUE_DUMP_IMAGE", new File(mWork, "game/default.image.bin").getPath());
        Process p = pb.start();
        StringBuilder out = new StringBuilder();
        try (BufferedReader r = new BufferedReader(new InputStreamReader(p.getInputStream(), StandardCharsets.UTF_8))) {
            String line;
            while ((line = r.readLine()) != null) {
                if (out.length() < 64 * 1024) {
                    out.append(line).append('\n');
                }
            }
        }
        int rc = p.waitFor();
        synchronized (mLog) {
            if (mLog.length() < 256 * 1024) {
                mLog.append("$ ").append(String.join(" ", cmd.subList(0, Math.min(cmd.size(), 4))))
                        .append(" ...\n").append(out);
            }
        }
        if (rc != 0) {
            throw new IOException("step failed (exit " + rc + "):\n" + tail(out.toString(), 1500));
        }
    }

    // ---- files ----------------------------------------------------------------------------

    private void unzip(InputStream raw, File to, String step) throws IOException {
        to.mkdirs();
        String root = to.getCanonicalPath() + File.separator;
        int count = 0;
        try (ZipInputStream zin = new ZipInputStream(new BufferedInputStream(raw))) {
            ZipEntry e;
            byte[] buf = new byte[1 << 16];
            while ((e = zin.getNextEntry()) != null) {
                File f = new File(to, e.getName());
                if (!f.getCanonicalPath().startsWith(root)) {
                    throw new IOException("bad path in archive: " + e.getName());
                }
                if (e.isDirectory()) {
                    f.mkdirs();
                    continue;
                }
                f.getParentFile().mkdirs();
                try (OutputStream out = new FileOutputStream(f)) {
                    int n;
                    while ((n = zin.read(buf)) > 0) {
                        out.write(buf, 0, n);
                    }
                }
                if (step != null && (++count % 200) == 0) {
                    mListener.onProgress(step, count, 0);
                }
            }
        }
    }

    private static String sha256(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] buf = new byte[1 << 16];
            int n;
            while ((n = in.read(buf)) > 0) {
                md.update(buf, 0, n);
            }
            StringBuilder sb = new StringBuilder();
            for (byte b : md.digest()) {
                sb.append(String.format("%02x", b));
            }
            return sb.toString();
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
    }

    static void deleteTree(File f) {
        if (f.isDirectory()) {
            File[] kids = f.listFiles();
            if (kids != null) {
                for (File k : kids) {
                    deleteTree(k);
                }
            }
        }
        f.delete();
    }

    private static void copy(File from, File to) throws IOException {
        try (InputStream in = new FileInputStream(from); OutputStream out = new FileOutputStream(to)) {
            byte[] buf = new byte[1 << 16];
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
            }
        }
    }

    private static void copyTree(File from, File to) throws IOException {
        to.mkdirs();
        File[] kids = from.listFiles();
        if (kids == null) {
            return;
        }
        for (File k : kids) {
            if (k.isDirectory()) {
                copyTree(k, new File(to, k.getName()));
            } else {
                copy(k, new File(to, k.getName()));
            }
        }
    }

    private static String readText(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            return new String(in.readAllBytes(), StandardCharsets.UTF_8);
        }
    }

    private static void writeText(File f, String s) throws IOException {
        try (OutputStream out = new FileOutputStream(f)) {
            out.write(s.getBytes(StandardCharsets.UTF_8));
        }
    }

    private static String tail(String s, int n) {
        return s.length() <= n ? s : "..." + s.substring(s.length() - n);
    }

    static boolean isDebuggable(Context c) {
        return (c.getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0;
    }
}

package io.github.zapiltar.kfprecomp;

import android.content.Context;
import android.net.Uri;

import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Custom Vulkan drivers for the Adreno GPU (such as Mesa Turnip), in the adrenotools package
 * format: a zip with a meta.json ("name", "libraryName") and the driver library. Each one is
 * unpacked into files/drivers/&lt;folder&gt;, private storage, which is where the game process
 * loads it from (through libadrenotools in librexgpu-xenos-vulkan.so).
 */
final class Drivers {
    private Drivers() {}

    static final String PREFS = "setup";
    /** The chosen driver's folder under files/drivers, or absent for the stock driver. */
    static final String KEY_DRIVER = "gpu_driver";

    static final class Driver {
        final String folder;
        final String name;
        final File library;

        Driver(String folder, String name, File library) {
            this.folder = folder;
            this.name = name;
            this.library = library;
        }
    }

    static File root(Context c) {
        return new File(c.getFilesDir(), "drivers");
    }

    /** The installed drivers, sorted by name. */
    static List<Driver> list(Context c) {
        List<Driver> out = new ArrayList<>();
        File[] dirs = root(c).listFiles();
        if (dirs == null) {
            return out;
        }
        for (File d : dirs) {
            Driver drv = read(d);
            if (drv != null) {
                out.add(drv);
            }
        }
        Collections.sort(out, (a, b) -> a.name.compareToIgnoreCase(b.name));
        return out;
    }

    private static Driver read(File dir) {
        try (InputStream in = new java.io.FileInputStream(new File(dir, "meta.json"))) {
            JSONObject meta = new JSONObject(new String(readAll(in), StandardCharsets.UTF_8));
            File lib = new File(dir, meta.getString("libraryName"));
            if (!lib.isFile()) {
                return null;
            }
            return new Driver(dir.getName(), meta.optString("name", dir.getName()), lib);
        } catch (IOException | org.json.JSONException e) {
            return null;
        }
    }

    /** The driver the game should load, or null for the stock driver. */
    static Driver selected(Context c) {
        String folder = c.getSharedPreferences(PREFS, Context.MODE_MULTI_PROCESS)
                .getString(KEY_DRIVER, null);
        if (folder == null || folder.isEmpty()) {
            return null;
        }
        return read(new File(root(c), folder));
    }

    static void select(Context c, Driver d) {
        c.getSharedPreferences(PREFS, Context.MODE_MULTI_PROCESS).edit()
                .putString(KEY_DRIVER, d == null ? "" : d.folder).commit();
    }

    /** Unpacks a driver zip. Returns the installed driver; throws with a readable message. */
    static Driver install(Context c, Uri zip) throws IOException {
        byte[] meta = null;
        List<String> names = new ArrayList<>();
        List<byte[]> bodies = new ArrayList<>();
        try (InputStream raw = c.getContentResolver().openInputStream(zip);
             ZipInputStream in = new ZipInputStream(raw)) {
            ZipEntry e;
            while ((e = in.getNextEntry()) != null) {
                if (e.isDirectory()) {
                    continue;
                }
                String n = e.getName();
                if (n.contains("/") || n.contains("\\") || n.startsWith(".")) {
                    continue;  // packages are flat; skip anything else
                }
                byte[] body = readAll(in);
                if (n.equals("meta.json")) {
                    meta = body;
                } else {
                    names.add(n);
                    bodies.add(body);
                }
            }
        }
        if (meta == null) {
            throw new IOException("This zip has no meta.json, so it is not a driver package.");
        }
        String name;
        String library;
        try {
            JSONObject m = new JSONObject(new String(meta, StandardCharsets.UTF_8));
            library = m.getString("libraryName");
            name = m.optString("name", library);
        } catch (org.json.JSONException ex) {
            throw new IOException("The driver's meta.json could not be read.");
        }
        if (!names.contains(library)) {
            throw new IOException("The zip does not contain " + library + ".");
        }
        String folder = name.replaceAll("[^A-Za-z0-9._-]+", "_");
        if (folder.isEmpty() || folder.startsWith(".")) {
            folder = "driver";
        }
        File dir = new File(root(c), folder);
        deleteTree(dir);
        if (!dir.mkdirs()) {
            throw new IOException("Could not create " + dir);
        }
        write(new File(dir, "meta.json"), meta);
        for (int i = 0; i < names.size(); i++) {
            write(new File(dir, names.get(i)), bodies.get(i));
        }
        Driver d = read(dir);
        if (d == null) {
            throw new IOException("The driver could not be installed.");
        }
        return d;
    }

    static void remove(Context c, Driver d) {
        Driver sel = selected(c);
        if (sel != null && sel.folder.equals(d.folder)) {
            select(c, null);
        }
        deleteTree(new File(root(c), d.folder));
    }

    private static void write(File f, byte[] body) throws IOException {
        try (FileOutputStream out = new FileOutputStream(f)) {
            out.write(body);
        }
    }

    private static byte[] readAll(InputStream in) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[1 << 16];
        int n;
        while ((n = in.read(buf)) > 0) {
            out.write(buf, 0, n);
        }
        return out.toByteArray();
    }

    private static void deleteTree(File f) {
        File[] kids = f.listFiles();
        if (kids != null) {
            for (File k : kids) {
                deleteTree(k);
            }
        }
        f.delete();
    }
}

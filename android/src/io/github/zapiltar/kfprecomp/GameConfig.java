package io.github.zapiltar.kfprecomp;

import android.content.Context;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

/**
 * The game's config file (kfp.toml in the app's external files folder), the same file the game
 * and its Start + Select menu read and save. Only plain "key = value" lines under "[scope]" headers
 * are handled, which is all the game writes; every other line is kept as it is.
 *
 * Names are full setting names such as "gpu.frame_limit": the last dot splits scope and key.
 */
final class GameConfig {
    private final File mFile;
    private final List<String> mLines = new ArrayList<>();

    GameConfig(Context context) {
        mFile = new File(context.getExternalFilesDir(null), "kfp.toml");
        try {
            if (mFile.exists()) {
                mLines.addAll(Files.readAllLines(mFile.toPath(), StandardCharsets.UTF_8));
            }
        } catch (IOException ignored) {
            // an unreadable file reads as empty; saving writes a new one
        }
    }

    /** The value's text without quotes, or fallback when it is not set. */
    String get(String name, String fallback) {
        int line = find(name);
        if (line < 0) {
            return fallback;
        }
        String text = mLines.get(line);
        String value = text.substring(text.indexOf('=') + 1).trim();
        int hash = value.startsWith("'") || value.startsWith("\"") ? -1 : value.indexOf('#');
        if (hash >= 0) {
            value = value.substring(0, hash).trim();
        }
        if (value.length() >= 2 && (value.startsWith("'") || value.startsWith("\""))) {
            value = value.substring(1, value.length() - 1);
        }
        return value;
    }

    double getDouble(String name, double fallback) {
        try {
            return Double.parseDouble(get(name, Double.toString(fallback)));
        } catch (NumberFormatException e) {
            return fallback;
        }
    }

    boolean getBool(String name, boolean fallback) {
        return Boolean.parseBoolean(get(name, Boolean.toString(fallback)));
    }

    void setString(String name, String value) {
        set(name, "'" + value.replace("'", "") + "'");
    }

    void setRaw(String name, String tomlValue) {
        set(name, tomlValue);
    }

    void save() {
        try {
            File parent = mFile.getParentFile();
            if (parent != null) {
                parent.mkdirs();
            }
            File part = new File(mFile.getPath() + ".part");
            Files.write(part.toPath(), (String.join("\n", mLines) + "\n").getBytes(StandardCharsets.UTF_8));
            if (!part.renameTo(mFile)) {
                part.delete();
            }
        } catch (IOException ignored) {
        }
    }

    // --- lines ------------------------------------------------------------------------------

    private static String scopeOf(String name) {
        return name.substring(0, name.lastIndexOf('.'));
    }

    private static String keyOf(String name) {
        return name.substring(name.lastIndexOf('.') + 1);
    }

    private static String header(String line) {
        String t = line.trim();
        if (t.startsWith("[") && t.endsWith("]") && !t.startsWith("[[")) {
            return t.substring(1, t.length() - 1).trim();
        }
        return null;
    }

    /** The line holding the setting, or -1. */
    private int find(String name) {
        String scope = scopeOf(name);
        String key = keyOf(name);
        String current = "";
        for (int i = 0; i < mLines.size(); i++) {
            String line = mLines.get(i);
            String h = header(line);
            if (h != null) {
                current = h;
                continue;
            }
            if (!current.equals(scope)) {
                continue;
            }
            int eq = line.indexOf('=');
            if (eq > 0 && line.substring(0, eq).trim().equals(key)) {
                return i;
            }
        }
        return -1;
    }

    private void set(String name, String tomlValue) {
        String entry = keyOf(name) + " = " + tomlValue;
        int line = find(name);
        if (line >= 0) {
            mLines.set(line, entry);
            return;
        }
        String scope = scopeOf(name);
        for (int i = 0; i < mLines.size(); i++) {
            if (scope.equals(header(mLines.get(i)))) {
                mLines.add(i + 1, entry);
                return;
            }
        }
        if (!mLines.isEmpty() && !mLines.get(mLines.size() - 1).trim().isEmpty()) {
            mLines.add("");
        }
        mLines.add("[" + scope + "]");
        mLines.add(entry);
    }
}

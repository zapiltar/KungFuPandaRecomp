package io.github.zapiltar.kfprecomp;

import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.os.Process;
import android.system.ErrnoException;
import android.system.Os;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;

import org.libsdl.app.SDLActivity;

/**
 * Runs the recompiled game: SDL loads libkfp.so (the ReXGlue title app) and calls its SDL_main.
 * The game is read from the disc image SetupActivity opened, through /proc/self/fd. Logs, saves
 * and caches go to the app's own external files folder
 * (Android/data/io.github.zapiltar.kfprecomp/files), which uninstalling the app removes.
 */
public class KfpActivity extends SDLActivity {
    /** Set on the intent that brings the app's screen back after Quit game. */
    static final String EXTRA_QUIT = "from_quit";
    /** The in-game menu's Quit game writes this file (kfp_menu.cpp); the activity watches for it. */
    private static final String QUIT_FILE = "quit_request";

    /** The disc image, opened in this (the game's) process. */
    private static ParcelFileDescriptor sDisc;
    private final Handler mHandler = new Handler(Looper.getMainLooper());

    @Override
    protected String[] getLibraries() {
        // Everything else (librex*.so, libc++_shared.so) is a dependency the linker resolves.
        return new String[] { "SDL3", "kfp" };
    }

    /**
     * The game library is the one built on this device (files/libkfpgame.so). A test APK that
     * was built with the game code on a PC carries libkfp.so instead.
     */
    @Override
    protected void onCreate(Bundle state) {
        if (sDisc == null && getIntent().getData() != null) {
            try {
                sDisc = getContentResolver().openFileDescriptor(getIntent().getData(), "r");
            } catch (IOException | RuntimeException e) {
                sDisc = null;
            }
        }
        File quit = new File(getExternalFilesDir(null), QUIT_FILE);
        quit.delete();
        useChosenDriver();
        // Builds made before the shader recipe, or an APK with a newer one (once, under a second).
        if (sDisc != null && ShaderPrep.needed(this)) {
            try (ParcelFileDescriptor copy = sDisc.dup();
                    FileInputStream in = new FileInputStream(copy.getFileDescriptor())) {
                ShaderPrep.prepare(this, in.getChannel(), null);
            } catch (IOException | RuntimeException e) {
                android.util.Log.w("kfp", "shader recipe: " + e);
            }
        }
        // 30 fps is the default until the renderer can hold 60 in busy scenes.
        GameConfig config = new GameConfig(this);
        boolean changed = false;
        if (config.get("gpu.frame_limit", null) == null) {
            config.setRaw("gpu.frame_limit", "30.0");
            changed = true;
        }
        // Measured on the Thor: about 2 ms a frame, no visible difference in this game.
        if (config.get("gpu.xenos.fast_shader_math", null) == null) {
            config.setRaw("gpu.xenos.fast_shader_math", "true");
            changed = true;
        }
        if (changed) {
            config.save();
        }
        super.onCreate(state);
        mHandler.postDelayed(new Runnable() {
            @Override
            public void run() {
                if (quit.exists()) {
                    quit.delete();
                    quitToApp();
                } else {
                    mHandler.postDelayed(this, 250);
                }
            }
        }, 250);
        // The game has run for a while: a direct start (SetupActivity) worked.
        new Handler(Looper.getMainLooper()).postDelayed(() ->
                getSharedPreferences("setup", MODE_MULTI_PROCESS).edit()
                        .putBoolean(SetupActivity.KEY_BOOT_PENDING, false).apply(), 15000);
    }

    /**
     * The Vulkan driver chosen on the Graphics tab. librexgpu-xenos-vulkan.so reads these when
     * the game creates its Vulkan instance and loads the driver with libadrenotools, falling back
     * to the system driver if that fails.
     */
    private void useChosenDriver() {
        Drivers.Driver d = Drivers.selected(this);
        try {
            if (d != null) {
                Os.setenv("REX_VULKAN_DRIVER", d.library.getAbsolutePath(), true);
                Os.setenv("REX_ADRENOTOOLS_HOOK_DIR", getApplicationInfo().nativeLibraryDir, true);
                // Mesa keeps compiled shaders here, so later starts skip most compiling.
                File cache = new File(getCacheDir(), "mesa_shader_cache");
                cache.mkdirs();
                Os.setenv("MESA_SHADER_CACHE_DIR", cache.getAbsolutePath(), true);
            } else {
                Os.unsetenv("REX_VULKAN_DRIVER");
            }
        } catch (ErrnoException ignored) {
        }
    }

    /**
     * Back to the app's screen. The game is not built to shut down cleanly, so its process
     * simply ends once the app's screen is showing; the menu saved the settings already.
     */
    private void quitToApp() {
        Intent intent = new Intent(this, SetupActivity.class);
        intent.putExtra(EXTRA_QUIT, true);
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
        startActivity(intent);
        mHandler.postDelayed(() -> Process.killProcess(Process.myPid()), 400);
    }

    @Override
    public void loadLibraries() {
        System.loadLibrary("SDL3");
        File built = GameBuilder.gameLibrary(this);
        if (built.exists()) {
            System.load(built.getAbsolutePath());
        } else {
            System.loadLibrary("kfp");
        }
    }

    @Override
    protected String getMainSharedObject() {
        File built = GameBuilder.gameLibrary(this);
        if (built.exists()) {
            return built.getAbsolutePath();
        }
        return getApplicationInfo().nativeLibraryDir + "/libkfp.so";
    }

    @Override
    protected String[] getArguments() {
        File root = getExternalFilesDir(null);
        String game = sDisc != null
                ? "/proc/self/fd/" + sDisc.getFd()
                : new File(root, "game").getAbsolutePath();
        return new String[] {
            "--title.game_root=" + game,
            "--app.root=" + root.getAbsolutePath(),
            "--ui.fullscreen=true",
            "--gpu.driver=vulkan",
        };
    }
}

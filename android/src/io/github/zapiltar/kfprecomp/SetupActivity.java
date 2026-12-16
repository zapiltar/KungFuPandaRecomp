package io.github.zapiltar.kfprecomp;

import android.app.Activity;
import android.content.Intent;
import android.content.UriPermission;
import android.content.res.ColorStateList;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.FileInputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/**
 * The app's own screen, in three tabs.
 *
 * Build: the player's own Kung Fu Panda (Xbox 360) disc image, picked with the system file picker
 * and read in place (nothing is copied), the on-device build, and Play.
 * Controls: button bindings. Graphics: aspect ratio, frame rate limit, render resolution and
 * anti-aliasing. Both edit kfp.toml, the file the game and its Start + Select menu use too.
 */
public class SetupActivity extends Activity {
    private static final int REQUEST_PICK_ISO = 1;
    private static final int REQUEST_PICK_DRIVER = 2;
    private static final String PREFS = "setup";
    private static final String KEY_ISO = "iso_uri";
    /** Set while a direct start is under way; KfpActivity clears it once the game runs. */
    static final String KEY_BOOT_PENDING = "boot_pending";

    /** Kept open while the game runs; the game opens it again through /proc/self/fd. */

    // --- look -------------------------------------------------------------------------------

    private static final int BG_TOP = Color.rgb(30, 24, 18);
    private static final int BG_BOTTOM = Color.rgb(14, 11, 9);
    private static final int CARD = Color.argb(255, 38, 32, 26);
    private static final int CARD_FOCUS = Color.argb(255, 58, 48, 36);
    private static final int ACCENT = Color.rgb(236, 190, 92);
    private static final int ACCENT_DARK = Color.rgb(64, 46, 18);
    private static final int TEXT = Color.rgb(240, 234, 222);
    private static final int TEXT_DIM = Color.rgb(166, 156, 140);
    private static final int TEXT_FAINT = Color.rgb(110, 102, 92);

    private float mDensity;

    // --- state ------------------------------------------------------------------------------

    private static final String[] TAB_NAMES = {"Build", "Controls", "Graphics"};
    private final List<TextView> mTabs = new ArrayList<>();
    private final List<View> mPages = new ArrayList<>();
    private int mTab;

    private TextView mDiscName;
    private TextView mDiscNote;
    private TextView mPick;
    private TextView mStatus;
    private ProgressBar mProgress;
    private TextView mPlay;
    private TextView mBuild;
    private boolean mBusy;
    private String mNotice;  // shown once under the status

    private GameConfig mConfig;
    private final List<Runnable> mRefreshers = new ArrayList<>();

    // --- bindings (same names and meaning as the game's kfp.button_map) ----------------------

    private static final String[][] BUTTONS = {
        {"a", "A"}, {"b", "B"}, {"x", "X"}, {"y", "Y"},
        {"lb", "Left bumper"}, {"rb", "Right bumper"},
        {"ls", "Left stick press"}, {"rs", "Right stick press"},
        {"up", "D-pad up"}, {"down", "D-pad down"}, {"left", "D-pad left"}, {"right", "D-pad right"},
        {"start", "Start"}, {"back", "Select"},
    };
    /** physical button index -> game button index. */
    private final int[] mMap = new int[BUTTONS.length];
    private int mCapturing = -1;
    private TextView[] mBindingValues;
    private View[] mBindingRows;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        mDensity = getResources().getDisplayMetrics().density;
        getWindow().setStatusBarColor(BG_TOP);
        getWindow().setNavigationBarColor(BG_BOTTOM);
        mConfig = new GameConfig(this);
        loadMap();

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackground(new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM,
                new int[] {BG_TOP, BG_BOTTOM}));
        root.addView(header(), new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));

        FrameLayout pages = new FrameLayout(this);
        mPages.add(page(buildTab()));
        mPages.add(page(controlsTab()));
        mPages.add(page(graphicsTab()));
        for (View p : mPages) {
            pages.addView(p);
        }
        root.addView(pages, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
        setContentView(root);
        selectTab(0);

        // "Open the game directly": start the game at once, unless the last direct start
        // never got the game running (then this screen stays, so a bad build cannot lock it out).
        android.content.SharedPreferences prefs = getSharedPreferences(PREFS, MODE_MULTI_PROCESS);
        boolean lastFailed = prefs.getBoolean(KEY_BOOT_PENDING, false);
        prefs.edit().putBoolean(KEY_BOOT_PENDING, false).commit();
        if (state == null && !getIntent().getBooleanExtra(KfpActivity.EXTRA_QUIT, false)
                && mConfig.getBool("kfp.boot_to_game", false) && savedIso() != null && hasGame()) {
            if (lastFailed) {
                mNotice = "The game did not start last time, so this screen opened instead.";
            } else {
                prefs.edit().putBoolean(KEY_BOOT_PENDING, true).commit();
                play();
            }
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        // The game's own menu may have changed the settings meanwhile.
        mConfig = new GameConfig(this);
        loadMap();
        for (Runnable r : mRefreshers) {
            r.run();
        }
        refreshBuild();
    }

    // --- layout helpers ---------------------------------------------------------------------

    private int dp(float v) {
        return Math.round(v * mDensity);
    }

    private TextView text(String s, float size, int color, boolean bold) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(size);
        t.setTextColor(color);
        t.setTypeface(Typeface.create(bold ? "sans-serif-medium" : "sans-serif", Typeface.NORMAL));
        t.setIncludeFontPadding(false);
        return t;
    }

    private GradientDrawable rounded(int fill, int stroke, float radius) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(dp(radius));
        if (stroke != 0) {
            d.setStroke(dp(2), stroke);
        }
        return d;
    }

    /** Background that lights up when focused (controller) or pressed (touch). */
    private Drawable selectable(int fill, int focusFill, int focusStroke, float radius) {
        StateListDrawable s = new StateListDrawable();
        s.addState(new int[] {android.R.attr.state_focused}, rounded(focusFill, focusStroke, radius));
        s.addState(new int[] {android.R.attr.state_pressed}, rounded(focusFill, 0, radius));
        s.addState(new int[] {}, rounded(fill, 0, radius));
        return s;
    }

    private TextView button(String label, boolean primary) {
        TextView b = text(label, 16, TEXT, true);
        b.setGravity(Gravity.CENTER);
        style(b, primary);
        b.setFocusable(true);
        b.setClickable(true);
        return b;
    }

    /** Gold for the main action of the moment, dark for the others. */
    private void style(TextView b, boolean primary) {
        b.setTextSize(primary ? 19 : 16);
        b.setTextColor(primary ? Color.rgb(30, 20, 8) : TEXT);
        b.setPadding(dp(22), dp(primary ? 15 : 12), dp(22), dp(primary ? 15 : 12));
        b.setBackground(primary
                ? selectable(ACCENT, Color.rgb(250, 214, 128), Color.WHITE, 14)
                : selectable(Color.argb(255, 52, 44, 36), CARD_FOCUS, ACCENT, 14));
    }

    private LinearLayout card() {
        LinearLayout c = new LinearLayout(this);
        c.setOrientation(LinearLayout.VERTICAL);
        c.setBackground(rounded(CARD, 0, 18));
        c.setPadding(dp(20), dp(16), dp(20), dp(16));
        return c;
    }

    private LinearLayout.LayoutParams gap(float top) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        p.topMargin = dp(top);
        return p;
    }

    private TextView sectionLabel(String s) {
        TextView t = text(s.toUpperCase(), 12, ACCENT, true);
        t.setLetterSpacing(0.12f);
        return t;
    }

    /** A scrolling, centred column for one tab. */
    private View page(LinearLayout column) {
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setVerticalScrollBarEnabled(false);
        FrameLayout centre = new FrameLayout(this);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                Math.min(dp(720), getResources().getDisplayMetrics().widthPixels - dp(48)),
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER_HORIZONTAL);
        column.setPadding(0, dp(8), 0, dp(28));
        centre.addView(column, lp);
        scroll.addView(centre);
        return scroll;
    }

    private View header() {
        LinearLayout bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setPadding(dp(28), dp(14), dp(28), dp(10));

        LinearLayout titles = new LinearLayout(this);
        titles.setOrientation(LinearLayout.VERTICAL);
        titles.addView(text("Kung Fu Panda", 22, TEXT, true));
        TextView sub = text("RECOMPILED", 11, ACCENT, true);
        sub.setLetterSpacing(0.3f);
        sub.setPadding(0, dp(3), 0, 0);
        titles.addView(sub);
        bar.addView(titles, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));

        LinearLayout tabs = new LinearLayout(this);
        tabs.setOrientation(LinearLayout.HORIZONTAL);
        tabs.setGravity(Gravity.CENTER_VERTICAL);
        tabs.setBackground(rounded(Color.argb(255, 26, 21, 16), 0, 24));
        tabs.setPadding(dp(4), dp(4), dp(4), dp(4));
        tabs.addView(hint("L1"));
        for (int i = 0; i < TAB_NAMES.length; i++) {
            final int index = i;
            TextView tab = text(TAB_NAMES[i], 15, TEXT_DIM, true);
            tab.setGravity(Gravity.CENTER);
            tab.setPadding(dp(20), dp(9), dp(20), dp(9));
            tab.setClickable(true);
            tab.setOnClickListener(v -> selectTab(index));
            mTabs.add(tab);
            tabs.addView(tab);
        }
        tabs.addView(hint("R1"));
        bar.addView(tabs);
        return bar;
    }

    private TextView hint(String s) {
        TextView t = text(s, 11, TEXT_FAINT, true);
        t.setPadding(dp(10), 0, dp(10), 0);
        return t;
    }

    private void selectTab(int index) {
        if (mBusy && index != 0) {
            return;  // the build runs on the Build tab
        }
        mTab = index;
        for (int i = 0; i < mTabs.size(); i++) {
            boolean on = i == index;
            mTabs.get(i).setTextColor(on ? Color.rgb(30, 20, 8) : TEXT_DIM);
            mTabs.get(i).setBackground(on ? rounded(ACCENT, 0, 20) : null);
            mPages.get(i).setVisibility(on ? View.VISIBLE : View.GONE);
        }
        View first = mPages.get(index).focusSearch(View.FOCUS_DOWN);
        if (index == 0) {
            refreshBuild();
        } else if (first != null) {
            first.requestFocus();
        } else {
            mPages.get(index).requestFocus();
        }
    }

    // --- Build tab --------------------------------------------------------------------------

    private LinearLayout buildTab() {
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);

        LinearLayout disc = card();
        disc.addView(sectionLabel("Disc image"));
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout names = new LinearLayout(this);
        names.setOrientation(LinearLayout.VERTICAL);
        mDiscName = text("", 18, TEXT, true);
        mDiscName.setSingleLine(true);
        mDiscName.setEllipsize(TextUtils.TruncateAt.MIDDLE);
        mDiscNote = text("", 13, TEXT_DIM, false);
        mDiscNote.setPadding(0, dp(5), 0, 0);
        names.addView(mDiscName);
        names.addView(mDiscNote);
        row.addView(names, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        mPick = button("Choose", false);
        mPick.setOnClickListener(v -> pick());
        LinearLayout.LayoutParams pickLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        pickLp.leftMargin = dp(16);
        row.addView(mPick, pickLp);
        disc.addView(row, gap(10));
        col.addView(disc, gap(0));

        LinearLayout game = card();
        game.addView(sectionLabel("Game"));
        mStatus = text("", 15, TEXT, false);
        mStatus.setLineSpacing(dp(3), 1f);
        game.addView(mStatus, gap(10));
        mProgress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        mProgress.setIndeterminate(false);
        android.graphics.drawable.ClipDrawable fill = new android.graphics.drawable.ClipDrawable(
                rounded(ACCENT, 0, 4), Gravity.START, android.graphics.drawable.ClipDrawable.HORIZONTAL);
        android.graphics.drawable.LayerDrawable bar = new android.graphics.drawable.LayerDrawable(
                new Drawable[] {rounded(Color.argb(255, 60, 52, 44), 0, 4), fill});
        bar.setId(0, android.R.id.background);
        bar.setId(1, android.R.id.progress);
        mProgress.setProgressDrawable(bar);
        mProgress.setVisibility(View.GONE);
        LinearLayout.LayoutParams barLp = gap(14);
        barLp.height = dp(8);
        game.addView(mProgress, barLp);

        mPlay = button("Play", true);
        mPlay.setOnClickListener(v -> play());
        game.addView(mPlay, gap(16));
        mBuild = button("Build game", false);
        mBuild.setOnClickListener(v -> build());
        game.addView(mBuild, gap(10));
        col.addView(game, gap(14));

        LinearLayout startup = card();
        startup.setPadding(dp(8), dp(14), dp(8), dp(8));
        TextView sl = sectionLabel("Start-up");
        sl.setPadding(dp(12), 0, 0, dp(6));
        startup.addView(sl);
        startup.addView(choiceRow("Open the game directly",
                "Skip this screen once the game is built. Turn it off again in the Start + Select menu.",
                new String[] {"Off", "On"},
                () -> mConfig.getBool("kfp.boot_to_game", false) ? 1 : 0,
                i -> mConfig.setRaw("kfp.boot_to_game", i == 1 ? "true" : "false")));
        startup.addView(choiceRow("Skip boot logos",
                "Leaves out the studio logos and the copyright screen when the game starts.",
                new String[] {"Off", "On"},
                () -> mConfig.getBool("kfp.skip_logos", false) ? 1 : 0,
                i -> mConfig.setRaw("kfp.skip_logos", i == 1 ? "true" : "false")));
        col.addView(startup, gap(14));

        TextView foot = text("Start + Select during play opens the options menu.", 13, TEXT_FAINT, false);
        foot.setGravity(Gravity.CENTER);
        col.addView(foot, gap(16));
        return col;
    }

    private Uri savedIso() {
        String s = getSharedPreferences(PREFS, MODE_MULTI_PROCESS).getString(KEY_ISO, null);
        if (s == null) {
            return null;
        }
        Uri uri = Uri.parse(s);
        for (UriPermission p : getContentResolver().getPersistedUriPermissions()) {
            if (p.getUri().equals(uri) && p.isReadPermission()) {
                return uri;
            }
        }
        return null;
    }

    /** The game library: built on this device, or (test APKs only) shipped in the APK. */
    private boolean hasGame() {
        return GameBuilder.isGameCurrent(this)
                || new java.io.File(getApplicationInfo().nativeLibraryDir, "libkfp.so").exists();
    }

    private void refreshBuild() {
        if (mStatus == null) {
            return;
        }
        Uri iso = savedIso();
        mPick.setEnabled(!mBusy);
        mBuild.setEnabled(!mBusy);
        mPlay.setEnabled(!mBusy);
        mPick.setAlpha(mBusy ? 0.4f : 1f);
        mBuild.setAlpha(mBusy ? 0.4f : 1f);
        if (mBusy) {
            return;
        }
        mProgress.setVisibility(View.GONE);
        if (iso == null) {
            mDiscName.setText("No disc image chosen");
            mDiscNote.setText("Your own dump of Kung Fu Panda for Xbox 360 (.iso). It is read where it is; nothing is copied.");
            mPick.setText("Choose");
            mStatus.setText("Choose your disc image to get started.");
            mPlay.setVisibility(View.GONE);
            mBuild.setVisibility(View.GONE);
            if (mTab == 0) mPick.requestFocus();
            return;
        }
        mDiscName.setText(displayName(iso));
        mDiscNote.setText("Read in place; nothing is copied.");
        mPick.setText("Change");
        if (!hasGame()) {
            boolean outdated = GameBuilder.gameLibrary(this).exists();
            mStatus.setText(outdated
                    ? "The app was updated, so the game needs building again. This takes a few minutes; keep the app open while it builds."
                    : "Before the first play, the game's code is built for this device from your disc. It takes a few minutes; keep the app open while it builds.");
            mPlay.setVisibility(View.GONE);
            mBuild.setVisibility(View.VISIBLE);
            mBuild.setText(outdated ? "Rebuild game" : "Build game");
            style(mBuild, true);
            if (mTab == 0) mBuild.requestFocus();
        } else {
            mStatus.setText(mNotice != null ? mNotice : "Ready to play.");
            mPlay.setVisibility(View.VISIBLE);
            mBuild.setVisibility(GameBuilder.gameLibrary(this).exists() ? View.VISIBLE : View.GONE);
            mBuild.setText("Rebuild game");
            style(mBuild, false);
            if (mTab == 0) mPlay.requestFocus();
        }
    }

    private void build() {
        Uri iso = savedIso();
        if (iso == null || mBusy) {
            return;
        }
        mBusy = true;
        refreshBuild();
        mPlay.setVisibility(View.GONE);
        mBuild.setVisibility(View.GONE);
        mStatus.setText("Starting...");
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        // Test builds may name another place to fetch the compiler from (adb am start --es).
        String urlOverride = GameBuilder.isDebuggable(this)
                ? getIntent().getStringExtra("toolchain_url") : null;
        GameBuilder builder = new GameBuilder(this, (step, done, total) -> runOnUiThread(() -> {
            mStatus.setText(total > 0 ? step + "   " + done + " / " + total
                    : done > 0 ? step + "   " + done : step);
            // A bar for the steps with a known length (download, compile); text for the rest.
            if (total > 0) {
                mProgress.setVisibility(View.VISIBLE);
                mProgress.setMax(1000);
                mProgress.setProgress((int) (1000L * Math.min(done, total) / total));
            } else {
                mProgress.setVisibility(View.GONE);
            }
        }));
        new Thread(() -> {
            String error = null;
            try (ParcelFileDescriptor disc = getContentResolver().openFileDescriptor(iso, "r")) {
                builder.ensureToolchain(urlOverride);
                builder.build(disc);
            } catch (Exception e) {
                error = e.getMessage() != null ? e.getMessage() : e.toString();
                GameBuilder.deleteTree(new java.io.File(getFilesDir(), "build"));
            }
            saveLog(builder.log() + (error != null ? "\nERROR: " + error + "\n" : ""));
            final String message = error;
            runOnUiThread(() -> {
                mBusy = false;
                getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                refreshBuild();
                if (message != null) {
                    mStatus.setText("The build failed: " + message);
                }
            });
        }, "GameBuilder").start();
    }

    private void saveLog(String text) {
        java.io.File dir = getExternalFilesDir("logs");
        if (dir == null) {
            return;
        }
        try (java.io.FileOutputStream out = new java.io.FileOutputStream(new java.io.File(dir, "build.log"))) {
            out.write(text.getBytes(StandardCharsets.UTF_8));
        } catch (IOException ignored) {
        }
    }

    private String displayName(Uri uri) {
        try (Cursor c = getContentResolver().query(uri,
                new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                return c.getString(0);
            }
        } catch (RuntimeException ignored) {
        }
        return uri.getLastPathSegment();
    }

    private void pick() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        startActivityForResult(i, REQUEST_PICK_ISO);
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == REQUEST_PICK_DRIVER) {
            if (result == RESULT_OK && data != null && data.getData() != null) {
                importDriver(data.getData());
            }
            return;
        }
        if (request != REQUEST_PICK_ISO || result != RESULT_OK || data == null || data.getData() == null) {
            return;
        }
        Uri uri = data.getData();
        String problem = checkDisc(uri);
        if (problem != null) {
            mStatus.setText(problem);
            return;
        }
        // Release the image chosen before, so the app keeps access to one file only.
        for (UriPermission p : getContentResolver().getPersistedUriPermissions()) {
            if (!p.getUri().equals(uri)) {
                getContentResolver().releasePersistableUriPermission(p.getUri(),
                        Intent.FLAG_GRANT_READ_URI_PERMISSION);
            }
        }
        getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        getSharedPreferences(PREFS, MODE_MULTI_PROCESS).edit().putString(KEY_ISO, uri.toString()).apply();
        refreshBuild();
    }

    /** Returns null for an Xbox 360 game disc image (XGD2/XGD3 GDFX), otherwise why not. */
    private String checkDisc(Uri uri) {
        // Byte offsets of the game partition in the disc layouts (as in the SDK's gdfx.cpp).
        long[] offsets = {0x00000000L, 0x0000FB20L, 0x00020600L, 0x02080000L, 0x0FD90000L};
        try (ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor(uri, "r");
             FileInputStream in = new FileInputStream(pfd.getFileDescriptor())) {
            FileChannel ch = in.getChannel();
            ByteBuffer buf = ByteBuffer.allocate(20);
            for (long base : offsets) {
                buf.clear();
                if (ch.read(buf, base + 32L * 0x800) == 20
                        && new String(buf.array(), StandardCharsets.US_ASCII).equals("MICROSOFT*XBOX*MEDIA")) {
                    return null;
                }
            }
            return "That file is not an Xbox 360 disc image. Choose the .iso of your game disc.";
        } catch (IOException | RuntimeException e) {
            return "The file could not be read: " + e.getMessage();
        }
    }

    private void play() {
        Uri iso = savedIso();
        if (iso == null || mBusy || !hasGame()) {
            refreshBuild();
            return;
        }
        // The game runs in its own process (":game"), which opens the disc image itself.
        Intent intent = new Intent(this, KfpActivity.class);
        intent.setData(iso);
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        startActivity(intent);
    }

    // --- Controls tab -----------------------------------------------------------------------

    private static int buttonIndex(String key) {
        for (int i = 0; i < BUTTONS.length; i++) {
            if (BUTTONS[i][0].equals(key)) {
                return i;
            }
        }
        return -1;
    }

    private void loadMap() {
        for (int i = 0; i < mMap.length; i++) {
            mMap[i] = i;
        }
        for (String pair : mConfig.get("kfp.button_map", "").split(",")) {
            String[] kv = pair.trim().split("=");
            if (kv.length == 2) {
                int from = buttonIndex(kv[0].trim());
                int to = buttonIndex(kv[1].trim());
                if (from >= 0 && to >= 0) {
                    mMap[from] = to;
                }
            }
        }
    }

    private void saveMap() {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < mMap.length; i++) {
            if (mMap[i] != i) {
                sb.append(sb.length() > 0 ? "," : "").append(BUTTONS[i][0]).append('=').append(BUTTONS[mMap[i]][0]);
            }
        }
        mConfig.setString("kfp.button_map", sb.toString());
        mConfig.save();
    }

    /** The physical button that now gives game button g, or -1. */
    private int physicalFor(int g) {
        for (int p = 0; p < mMap.length; p++) {
            if (mMap[p] == g) {
                return p;
            }
        }
        return -1;
    }

    /** Physical p now gives game button g; the button that gave g takes over p's old job. */
    private void bind(int g, int p) {
        int previous = physicalFor(g);
        int oldJob = mMap[p];
        mMap[p] = g;
        if (previous >= 0 && previous != p) {
            mMap[previous] = oldJob;
        }
    }

    private LinearLayout controlsTab() {
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        LinearLayout c = card();
        c.addView(sectionLabel("Button bindings"));
        TextView how = text("Choose a game button, then press the controller button you want for it. "
                + "The two buttons swap jobs.", 14, TEXT_DIM, false);
        c.addView(how, gap(8));
        col.addView(c, gap(0));

        mBindingValues = new TextView[BUTTONS.length];
        mBindingRows = new View[BUTTONS.length];
        LinearLayout list = card();
        list.setPadding(dp(8), dp(8), dp(8), dp(8));
        for (int i = 0; i < BUTTONS.length; i++) {
            final int g = i;
            boolean reserved = BUTTONS[i][0].equals("start") || BUTTONS[i][0].equals("back");
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(dp(14), dp(11), dp(14), dp(11));
            row.setBackground(selectable(Color.TRANSPARENT, CARD_FOCUS, ACCENT, 12));
            row.addView(text(BUTTONS[i][1], 16, reserved ? TEXT_DIM : TEXT, false),
                    new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
            TextView value = text("", 15, ACCENT, true);
            value.setPadding(dp(12), dp(5), dp(12), dp(5));
            value.setBackground(rounded(ACCENT_DARK, 0, 10));
            row.addView(value);
            if (!reserved) {
                row.setFocusable(true);
                row.setClickable(true);
                row.setOnClickListener(v -> startCapture(g));
            }
            mBindingValues[i] = value;
            mBindingRows[i] = row;
            list.addView(row);
        }
        col.addView(list, gap(12));

        TextView note = text("Start and Select stay as they are: pressed together they open the options menu.",
                13, TEXT_FAINT, false);
        col.addView(note, gap(12));
        TextView reset = button("Reset to defaults", false);
        reset.setOnClickListener(v -> {
            for (int i = 0; i < mMap.length; i++) mMap[i] = i;
            mCapturing = -1;
            saveMap();
            refreshBindings();
        });
        col.addView(reset, gap(12));
        mRefreshers.add(this::refreshBindings);
        refreshBindings();
        return col;
    }

    private void refreshBindings() {
        if (mBindingValues == null) {
            return;
        }
        for (int g = 0; g < BUTTONS.length; g++) {
            if (g == mCapturing) {
                mBindingValues[g].setText("Press a button...");
                continue;
            }
            int p = physicalFor(g);
            mBindingValues[g].setText(p >= 0 ? BUTTONS[p][1] : "None");
        }
    }

    private void startCapture(int g) {
        mCapturing = g;
        refreshBindings();
    }

    /** The binding name of a controller key, or -1 for keys that cannot be bound. */
    private static int physicalOf(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_BUTTON_A: return buttonIndex("a");
            case KeyEvent.KEYCODE_BUTTON_B: return buttonIndex("b");
            case KeyEvent.KEYCODE_BUTTON_X: return buttonIndex("x");
            case KeyEvent.KEYCODE_BUTTON_Y: return buttonIndex("y");
            case KeyEvent.KEYCODE_BUTTON_L1: return buttonIndex("lb");
            case KeyEvent.KEYCODE_BUTTON_R1: return buttonIndex("rb");
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return buttonIndex("ls");
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return buttonIndex("rs");
            case KeyEvent.KEYCODE_DPAD_UP: return buttonIndex("up");
            case KeyEvent.KEYCODE_DPAD_DOWN: return buttonIndex("down");
            case KeyEvent.KEYCODE_DPAD_LEFT: return buttonIndex("left");
            case KeyEvent.KEYCODE_DPAD_RIGHT: return buttonIndex("right");
            default: return -1;
        }
    }

    // --- Graphics tab -----------------------------------------------------------------------

    /** One setting with a fixed list of choices, changed with left/right, A or a tap. */
    private View choiceRow(String label, String help, String[] names, IntSupplier current, IntConsumer apply) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(dp(16), dp(13), dp(16), dp(13));
        row.setBackground(selectable(Color.TRANSPARENT, CARD_FOCUS, ACCENT, 12));
        row.setFocusable(true);
        row.setClickable(true);

        LinearLayout texts = new LinearLayout(this);
        texts.setOrientation(LinearLayout.VERTICAL);
        texts.addView(text(label, 16, TEXT, false));
        if (help != null) {
            TextView h = text(help, 12, TEXT_DIM, false);
            h.setPadding(0, dp(4), 0, 0);
            texts.addView(h);
        }
        row.addView(texts, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));

        TextView left = text("‹", 22, TEXT_FAINT, true);
        TextView value = text("", 15, ACCENT, true);
        value.setGravity(Gravity.CENTER);
        value.setMinWidth(dp(130));
        TextView right = text("›", 22, TEXT_FAINT, true);
        row.addView(left);
        row.addView(value);
        row.addView(right);

        Runnable refresh = () -> value.setText(names[Math.max(0, Math.min(names.length - 1, current.get()))]);
        java.util.function.IntConsumer step = dir -> {
            int next = (current.get() + dir + names.length) % names.length;
            apply.accept(next);
            mConfig.save();
            refresh.run();
        };
        row.setOnClickListener(v -> step.accept(1));
        left.setOnClickListener(v -> step.accept(-1));
        right.setOnClickListener(v -> step.accept(1));
        row.setOnKeyListener((v, keyCode, event) -> {
            if (event.getAction() != KeyEvent.ACTION_DOWN) {
                return false;
            }
            if (keyCode == KeyEvent.KEYCODE_DPAD_LEFT) {
                step.accept(-1);
                return true;
            }
            if (keyCode == KeyEvent.KEYCODE_DPAD_RIGHT) {
                step.accept(1);
                return true;
            }
            return false;
        });
        mRefreshers.add(refresh);
        refresh.run();
        return row;
    }

    interface IntSupplier { int get(); }
    interface IntConsumer { void accept(int v); }

    private static int indexOf(int[] values, int v, int fallback) {
        for (int i = 0; i < values.length; i++) {
            if (values[i] == v) {
                return i;
            }
        }
        return fallback;
    }

    private static int indexOf(double[] values, double v, int fallback) {
        for (int i = 0; i < values.length; i++) {
            if (values[i] == v) return i;
        }
        return fallback;
    }

    private LinearLayout graphicsTab() {
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);

        LinearLayout display = card();
        display.setPadding(dp(8), dp(14), dp(8), dp(8));
        TextView l1 = sectionLabel("Display");
        l1.setPadding(dp(12), 0, 0, dp(6));
        display.addView(l1);
        display.addView(choiceRow("Aspect ratio", "The game is 16:9, like the Thor's screen.",
                new String[] {"Original", "Stretch to screen"},
                () -> mConfig.getBool("gpu.xenos.present_letterbox", true) ? 0 : 1,
                i -> mConfig.setRaw("gpu.xenos.present_letterbox", i == 0 ? "true" : "false")));
        final double[] fps = {30, 60, 120, 0};
        display.addView(choiceRow("Frame rate limit", null,
                new String[] {"30 fps", "60 fps", "120 fps", "Off"},
                () -> indexOf(fps, mConfig.getDouble("gpu.frame_limit", 30), 0),
                i -> mConfig.setRaw("gpu.frame_limit", fps[i] + "")));
        final int[] queued = {1, 2, 3};
        display.addView(choiceRow("Queued frames",
                "Frames drawn ahead of the screen. Fewer lowers input delay; 1 may cost some frame rate.",
                new String[] {"1", "2", "3 (original)"},
                () -> indexOf(queued, (int) mConfig.getDouble("gpu.vulkan.frames_queued", 3), 2),
                i -> mConfig.setRaw("gpu.vulkan.frames_queued", Integer.toString(queued[i]))));
        display.addView(choiceRow("Smooth frame pacing",
                "Holds the game to the frame rate limit so every frame is shown evenly.",
                new String[] {"On", "Off"},
                () -> mConfig.getBool("kfp.smooth_frames", true) ? 0 : 1,
                i -> mConfig.setRaw("kfp.smooth_frames", i == 0 ? "true" : "false")));
        display.addView(choiceRow("VSync", "Stops tearing. Off can lower input delay.",
                new String[] {"On", "Off"},
                () -> mConfig.getBool("gpu.vsync", true) ? 0 : 1,
                i -> mConfig.setRaw("gpu.vsync", i == 0 ? "true" : "false")));
        col.addView(display, gap(0));

        LinearLayout quality = card();
        quality.setPadding(dp(8), dp(14), dp(8), dp(8));
        TextView l2 = sectionLabel("Image quality");
        l2.setPadding(dp(12), 0, 0, dp(6));
        quality.addView(l2);
        final double[] scales = {1, 2, 3};
        quality.addView(choiceRow("Internal resolution", "Higher is sharper and needs more GPU power.",
                new String[] {"720p (native)", "1440p (2×)", "2160p (3×)"},
                () -> indexOf(scales, mConfig.getDouble("gpu.resolution_scale_x", 1), 0),
                i -> {
                    mConfig.setRaw("gpu.resolution_scale_x", Integer.toString((int) scales[i]));
                    mConfig.setRaw("gpu.resolution_scale_y", Integer.toString((int) scales[i]));
                }));
        final String[] effects = {"none", "fxaa", "fxaa_extreme"};
        quality.addView(choiceRow("Anti-aliasing", "Smooths jagged edges.",
                new String[] {"Off", "FXAA", "FXAA (strong)"},
                () -> {
                    String e = mConfig.get("gpu.xenos.swap_post_effect", "none");
                    for (int i = 0; i < effects.length; i++) if (effects[i].equals(e)) return i;
                    return 0;
                },
                i -> mConfig.setString("gpu.xenos.swap_post_effect", effects[i])));
        final int[] shadows = {512, 1024, 2048};
        quality.addView(choiceRow("Shadow quality", "Sharper shadows need more GPU power.",
                new String[] {"512", "1024 (original)", "2048"},
                () -> indexOf(shadows, (int) mConfig.getDouble("kfp.shadow_map_size", 1024), 1),
                i -> mConfig.setRaw("kfp.shadow_map_size", Integer.toString(shadows[i]))));
        final int[] distances = {50, 75, 100, 150};
        quality.addView(choiceRow("Shadow distance",
                "How far away objects still cast shadows. 50% roughly halves the shadow work.",
                new String[] {"50%", "75%", "100% (original)", "150%"},
                () -> indexOf(distances, (int) mConfig.getDouble("kfp.shadow_distance", 100), 2),
                i -> mConfig.setRaw("kfp.shadow_distance", Integer.toString(distances[i]))));
        final int[] grass = {25, 50, 75, 100};
        quality.addView(choiceRow("Grass density",
                "Less grass is faster, about 2 ms at 50% and 3 ms at 25%. Can also be changed during play.",
                new String[] {"25%", "50%", "75%", "100% (original)"},
                () -> indexOf(grass, (int) mConfig.getDouble("kfp.grass_density", 100), 3),
                i -> mConfig.setRaw("kfp.grass_density", Integer.toString(grass[i]))));
        final int[] reflections = {192, 256, 384};
        quality.addView(choiceRow("Water reflections",
                "Lower is blurrier and saves GPU power, about 4 ms at 192.",
                new String[] {"192", "256", "384 (original)"},
                () -> indexOf(reflections, (int) mConfig.getDouble("kfp.reflection_size", 384), 2),
                i -> mConfig.setRaw("kfp.reflection_size", Integer.toString(reflections[i]))));
        quality.addView(choiceRow("Fast shader math",
                "About 2 ms faster per frame. Off is exact to the Xbox 360, for comparing.",
                new String[] {"Off", "On"},
                () -> mConfig.getBool("gpu.xenos.fast_shader_math", true) ? 1 : 0,
                i -> mConfig.setRaw("gpu.xenos.fast_shader_math", i == 1 ? "true" : "false")));
        col.addView(quality, gap(14));

        mDriverCard = card();
        mDriverCard.setPadding(dp(8), dp(14), dp(8), dp(8));
        fillDriverCard();
        col.addView(mDriverCard, gap(14));

        LinearLayout soon = card();
        soon.addView(sectionLabel("Coming later"));
        TextView s = text("Upscaling with AMD FSR 1 or Snapdragon Game Super Resolution, and image sharpening. "
                + "(DLSS needs an Nvidia GPU, so it cannot run on Android devices.)", 14, TEXT_DIM, false);
        soon.addView(s, gap(8));
        col.addView(soon, gap(14));

        TextView note = text("Changes apply the next time the game starts. Start + Select in game changes the frame rate and VSync at once.",
                13, TEXT_FAINT, false);
        col.addView(note, gap(14));
        return col;
    }

    // --- GPU driver ---------------------------------------------------------------------------

    private LinearLayout mDriverCard;

    /** Stock driver or an imported one (Turnip and the like); rebuilt after an import. */
    private void fillDriverCard() {
        mDriverCard.removeAllViews();
        TextView label = sectionLabel("GPU driver");
        label.setPadding(dp(12), 0, 0, dp(6));
        mDriverCard.addView(label);

        java.util.List<Drivers.Driver> drivers = Drivers.list(this);
        String[] names = new String[drivers.size() + 1];
        names[0] = "Stock (Qualcomm)";
        for (int i = 0; i < drivers.size(); i++) {
            names[i + 1] = drivers.get(i).name;
        }
        mDriverCard.addView(choiceRow("Vulkan driver",
                "Turnip is an open-source driver that can be faster. If the game fails to start with it, "
                        + "it falls back to the stock driver.",
                names,
                () -> {
                    Drivers.Driver sel = Drivers.selected(this);
                    if (sel == null) return 0;
                    for (int i = 0; i < drivers.size(); i++) {
                        if (drivers.get(i).folder.equals(sel.folder)) return i + 1;
                    }
                    return 0;
                },
                i -> Drivers.select(this, i == 0 ? null : drivers.get(i - 1))));

        LinearLayout buttons = new LinearLayout(this);
        buttons.setOrientation(LinearLayout.HORIZONTAL);
        buttons.setPadding(dp(16), dp(8), dp(16), dp(8));
        TextView add = button("Import driver (.zip)", false);
        add.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("application/zip");
            i.putExtra(Intent.EXTRA_MIME_TYPES, new String[] {"application/zip", "application/octet-stream"});
            startActivityForResult(i, REQUEST_PICK_DRIVER);
        });
        buttons.addView(add);
        Drivers.Driver sel = Drivers.selected(this);
        if (sel != null) {
            TextView remove = button("Remove this driver", false);
            remove.setOnClickListener(v -> {
                Drivers.remove(this, sel);
                fillDriverCard();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.leftMargin = dp(12);
            buttons.addView(remove, lp);
        }
        mDriverCard.addView(buttons);
        mDriverStatus = text("Driver packages in the adrenotools format (meta.json and a .so), "
                + "like the ones Eden and other emulators use.", 12, TEXT_FAINT, false);
        mDriverStatus.setPadding(dp(16), dp(4), dp(16), dp(6));
        mDriverCard.addView(mDriverStatus);
    }

    private TextView mDriverStatus;

    private void importDriver(Uri uri) {
        try {
            Drivers.Driver d = Drivers.install(this, uri);
            Drivers.select(this, d);
            fillDriverCard();
            mDriverStatus.setText("Installed and chosen: " + d.name);
        } catch (java.io.IOException | RuntimeException e) {
            mDriverStatus.setText("Could not import the driver: " + e.getMessage());
        }
    }

    // --- keys -------------------------------------------------------------------------------

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        int code = event.getKeyCode();
        if (mCapturing >= 0) {
            // The next controller button becomes the binding; Back (the system key) cancels.
            if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0) {
                int p = physicalOf(code);
                if (p >= 0) {
                    bind(mCapturing, p);
                    int done = mCapturing;
                    mCapturing = -1;
                    saveMap();
                    refreshBindings();
                    mBindingRows[done].requestFocus();
                } else if (code == KeyEvent.KEYCODE_BACK) {
                    mCapturing = -1;
                    refreshBindings();
                }
            }
            return true;
        }
        if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0) {
            if (code == KeyEvent.KEYCODE_BUTTON_L1) {
                selectTab((mTab + TAB_NAMES.length - 1) % TAB_NAMES.length);
                return true;
            }
            if (code == KeyEvent.KEYCODE_BUTTON_R1) {
                selectTab((mTab + 1) % TAB_NAMES.length);
                return true;
            }
            if (mBusy && code == KeyEvent.KEYCODE_BACK) {
                return true;  // the build must finish in the foreground
            }
            // The Start button plays, like the game's own title screen.
            if (code == KeyEvent.KEYCODE_BUTTON_START && mPlay.getVisibility() == View.VISIBLE && !mBusy) {
                play();
                return true;
            }
        }
        return super.dispatchKeyEvent(event);
    }
}

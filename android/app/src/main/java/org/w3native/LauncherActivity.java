package org.w3native;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RadialGradient;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.provider.Settings;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

// Start screen in the spirit of the game's menus: the game folder, languages, resolution and the rest in tabs, then
// the game (GameActivity). Settings live in the "w3" preferences and go to the game as intent extras.
public class LauncherActivity extends Activity {
    // palette: night, steel, silver text, blood red, old gold
    static final int RED = 0xffa3191c, RED_DARK = 0xff520b0d, RED_GLOW = 0xffe0383a;
    static final int STEEL = 0xff24272a, STEEL_LIGHT = 0xff3c4045, STEEL_EDGE = 0xff6e7378;
    static final int TEXT = 0xffe6e1d6, TEXT_DIM = 0xff98968f, GOLD = 0xffcfa75a;
    static final int PICK_FOLDER = 1;

    SharedPreferences prefs;
    Typeface serif, serifBold, condensed, condensedBold;
    Backdrop backdrop;
    TextView playButton, gameText, statusText, textValue, speechValue, resValue, driverValue;
    String gamePath = "";
    List<String> textLangs = new ArrayList<>(), speechLangs = new ArrayList<>();
    List<int[]> resolutions = new ArrayList<>();
    boolean scanned;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        getWindow().setFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN, WindowManager.LayoutParams.FLAG_FULLSCREEN);
        if (Build.VERSION.SDK_INT >= 28)
            getWindow().getAttributes().layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        prefs = getSharedPreferences("w3", MODE_PRIVATE);
        serif = Typeface.create(Typeface.SERIF, Typeface.NORMAL);
        serifBold = Typeface.create(Typeface.SERIF, Typeface.BOLD);
        condensed = Typeface.create("sans-serif-condensed", Typeface.NORMAL);
        condensedBold = Typeface.create("sans-serif-condensed", Typeface.BOLD);
        gamePath = prefs.getString("game", "");
        buildUi();
    }

    @Override
    protected void onResume() {
        super.onResume();
        hideSystemUi();
        if (backdrop != null) backdrop.setRunning(true);
        if (Build.VERSION.SDK_INT >= 30 && !Environment.isExternalStorageManager()) {
            status("ALLOW ACCESS TO ALL FILES, THEN COME BACK", GOLD);
            try {
                startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName())));
            } catch (Exception e) {
                startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            }
            return;
        }
        refreshGame();
        if (!scanned && !isGame(gamePath)) scan(false);
        if (new File(gamePath, "w3native/java_crash.txt").isFile()) status("THE LAST RUN FAILED: SEE SYSTEM > LAST RUN", RED_GLOW);
    }

    @Override
    protected void onPause() {
        super.onPause();
        if (backdrop != null) backdrop.setRunning(false);
    }

    @Override
    public void onWindowFocusChanged(boolean f) {
        super.onWindowFocusChanged(f);
        if (f) hideSystemUi();
    }

    void hideSystemUi() {
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
    }

    int dp(float v) { return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()); }

    // ---------------------------------------------------------------- UI
    static final String[] TABS = {"GAME", "GRAPHICS", "CONTROLS", "SYSTEM"};
    final LinearLayout[] tabPages = new LinearLayout[TABS.length];
    final TextView[] tabLabels = new TextView[TABS.length];
    View tabIndicator;
    ScrollView optScroll;
    int curTab = -1;

    void buildUi() {
        FrameLayout root = new FrameLayout(this);
        backdrop = new Backdrop(this);
        root.addView(backdrop, new FrameLayout.LayoutParams(-1, -1));

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setPadding(dp(30), dp(16), dp(30), dp(22));
        root.addView(row, new FrameLayout.LayoutParams(-1, -1));

        // left: title and the main buttons
        LinearLayout left = new LinearLayout(this);
        left.setOrientation(LinearLayout.VERTICAL);
        row.addView(left, new LinearLayout.LayoutParams(0, -1, 1f));
        left.addView(label("THE", 13, TEXT_DIM, serifBold, 0.5f));
        TextView title = label("WITCHER", 40, TEXT, serifBold, 0.06f);
        title.setSingleLine(true);
        title.setShadowLayer(dp(14), 0, dp(2), 0xff000000);
        left.addView(title);
        LinearLayout sub = new LinearLayout(this);
        sub.setGravity(Gravity.CENTER_VERTICAL);
        sub.addView(label("WILD HUNT", 13, TEXT_DIM, serifBold, 0.45f));
        TextView three = label("  III", 18, RED_GLOW, serifBold, 0.1f);
        sub.addView(three);
        left.addView(sub);
        TextView native_ = label("NATIVE  •  ANDROID", 10, GOLD, condensedBold, 0.35f);
        native_.setPadding(dp(2), dp(6), 0, dp(14));
        left.addView(native_);

        playButton = menuButton("PLAY", true);
        playButton.setOnClickListener(v -> play());
        left.addView(playButton, buttonLp());
        TextView folder = menuButton("GAME FOLDER", false);
        folder.setOnClickListener(v -> chooseFolder());
        left.addView(folder, buttonLp());
        TextView exit = menuButton("EXIT", false);
        exit.setOnClickListener(v -> finishAndRemoveTask());
        left.addView(exit, buttonLp());

        left.addView(new View(this), new LinearLayout.LayoutParams(1, 0, 1f));
        gameText = label("", 10, TEXT_DIM, condensed, 0f);
        left.addView(gameText);
        left.addView(label(BuildConfig.VERSION_NAME.toUpperCase(Locale.ROOT), 9, 0xff6b6a66, condensed, 0.2f));

        // right: the settings panel
        LinearLayout panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setBackground(new PanelDrawable());
        panel.setPadding(dp(16), dp(10), dp(16), dp(10));
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(dp(370), -1);
        plp.leftMargin = dp(24);
        row.addView(panel, plp);

        LinearLayout tabRow = new LinearLayout(this);
        for (int i = 0; i < TABS.length; i++) {
            final int k = i;
            TextView tl = label(TABS[i], 12, TEXT_DIM, condensedBold, 0.15f);
            tl.setGravity(Gravity.CENTER);
            tl.setPadding(0, dp(8), 0, dp(8));
            tl.setBackground(rowBg());
            tl.setOnClickListener(v -> selectTab(k, true));
            tabLabels[i] = tl;
            tabRow.addView(tl, new LinearLayout.LayoutParams(0, -2, 1f));
        }
        panel.addView(tabRow, new LinearLayout.LayoutParams(-1, -2));
        FrameLayout bar = new FrameLayout(this);
        View rule = new View(this);
        rule.setBackgroundColor(0x55a3191c);
        bar.addView(rule, new FrameLayout.LayoutParams(-1, dp(1), Gravity.BOTTOM));
        tabIndicator = new View(this);
        tabIndicator.setBackgroundColor(RED);
        bar.addView(tabIndicator, new FrameLayout.LayoutParams(0, dp(3), Gravity.BOTTOM));
        panel.addView(bar, new LinearLayout.LayoutParams(-1, dp(3)));
        tabRow.addOnLayoutChangeListener((v, l, t, r, bt, ol, ot, or, ob) -> { if (r - l != or - ol) placeIndicator(false); });

        optScroll = new ScrollView(this);
        optScroll.setVerticalScrollBarEnabled(false);
        optScroll.setOverScrollMode(View.OVER_SCROLL_NEVER);
        FrameLayout pages = new FrameLayout(this);
        optScroll.addView(pages);
        panel.addView(optScroll, new LinearLayout.LayoutParams(-1, 0, 1f));
        for (int i = 0; i < TABS.length; i++) {
            LinearLayout pg = new LinearLayout(this);
            pg.setOrientation(LinearLayout.VERTICAL);
            pg.setPadding(0, dp(6), 0, dp(6));
            pg.setVisibility(View.GONE);
            pages.addView(pg, new FrameLayout.LayoutParams(-1, -2));
            tabPages[i] = pg;
        }

        // GAME
        LinearLayout pg = tabPages[0];
        textValue = chooserRow(pg, "TEXT LANGUAGE", "Subtitles and menus: the languages installed in the game folder",
                d -> stepLang(textLangs, "lang", d, textValue), () -> pickLang("TEXT LANGUAGE", textLangs, "lang", textValue));
        speechValue = chooserRow(pg, "VOICES", "Spoken language: the voice packs installed in the game folder",
                d -> stepLang(speechLangs, "speech", d, speechValue), () -> pickLang("VOICES", speechLangs, "speech", speechValue));
        toggleRow(pg, "VIDEOS", "The menu background, the intro and the cutscene movies", "video", true);

        // GRAPHICS
        pg = tabPages[1];
        resValue = chooserRow(pg, "RESOLUTION", "What the game draws at; the picture is stretched to the screen (lower: faster and cooler)",
                this::stepRes, this::pickRes);
        qualityValue = chooserRow(pg, "QUALITY", "Graphics preset written before the start (the GPU is the limit now: lower is faster)",
                this::stepQuality, () -> pickFrom("QUALITY", java.util.Arrays.asList(QUALITY), prefs.getInt("quality", 0), i -> { setQuality(i); bump(qualityValue); }));
        showQuality();
        gpuModeValue = chooserRow(pg, "TURNIP MODE", "How the GPU draws: in its tile memory (GMEM, usually faster) or straight to memory (SYSMEM)",
                d -> setGpuMode((prefs.getInt("gpumode", 0) + d + GPU_MODES.length) % GPU_MODES.length),
                () -> pickFrom("TURNIP MODE", java.util.Arrays.asList(GPU_MODES), prefs.getInt("gpumode", 0), i -> { setGpuMode(i); bump(gpuModeValue); }));
        setGpuMode(prefs.getInt("gpumode", 0));
        worldValue = chooserRow(pg, "WORLD RESOLUTION", "The 3D world drawn smaller than RESOLUTION and scaled up; menus, text and the map stay sharp. The strongest way to unload the GPU",
                d -> setWorld((prefs.getInt("world", 0) + d + WORLD.length) % WORLD.length),
                () -> pickFrom("WORLD RESOLUTION", java.util.Arrays.asList(WORLD), prefs.getInt("world", 0), i -> { setWorld(i); bump(worldValue); }));
        setWorld(prefs.getInt("world", 0));
        loadValue = chooserRow(pg, "RENDER LOAD", "LIGHT updates the ambient light less often and leaves out refraction in water and hot air, local reflections and the finest character shadows; MINIMUM also small grass, tree shadows and the extra light on characters",
                d -> setLoad((prefs.getInt("renderload", 0) + d + LOAD.length) % LOAD.length),
                () -> pickFrom("RENDER LOAD", java.util.Arrays.asList(LOAD), prefs.getInt("renderload", 0), i -> { setLoad(i); bump(loadValue); }));
        setLoad(prefs.getInt("renderload", 0));
        texValue = chooserRow(pg, "TEXTURE DETAIL", "Lower: the GPU reads smaller versions of the textures (less memory traffic, cooler), the picture a little softer",
                d -> setTex((prefs.getInt("texdetail", 0) + d + TEX.length) % TEX.length),
                () -> pickFrom("TEXTURE DETAIL", java.util.Arrays.asList(TEX), prefs.getInt("texdetail", 0), i -> { setTex(i); bump(texValue); }));
        setTex(prefs.getInt("texdetail", 0));
        tessValue = chooserRow(pg, "TESSELLATION", "How finely the GPU splits the ground into triangles. Lower: less GPU work, a flatter ground; OFF may leave objects slightly above or in the ground",
                d -> setTess((prefs.getInt("tess", 0) + d + TESS.length) % TESS.length),
                () -> pickFrom("TESSELLATION", java.util.Arrays.asList(TESS), prefs.getInt("tess", 0), i -> { setTess(i); bump(tessValue); }));
        setTess(prefs.getInt("tess", 0));
        toggleRow(pg, "LIGHT SHADERS", "The ground's shader reads equal materials once instead of 4 times, the sun's shadows take fewer samples where they have no edge, the sea's waves take 2 steps instead of 20, the last 5 passes over the whole picture are drawn as one; with TESSELLATION OFF the ground is also drawn without the tessellation stages. The picture should stay the same", "lightground", true);
        LinearLayout drvRow = optionRow(pg, "VULKAN DRIVER  (TURNIP REQUIRED)", "Turnip from <game folder>/w3native/driver (.zip or .so): the phone's own driver lacks what the game needs");
        driverValue = label("", 11, GOLD, condensedBold, 0.05f);
        driverValue.setMaxWidth(dp(120));
        driverValue.setGravity(Gravity.END);
        drvRow.addView(driverValue);
        toggleRow(pg, "USE TURNIP", "Off: the system Vulkan driver", "turnip", true);
        fpsValue = chooserRow(pg, "FRAME LIMIT", "Even frame times instead of a wandering rate. 30 and 60 are the smoothest; 40 and 45 are less even while Android keeps the screen at 60 Hz",
                d -> setFps((fpsIndex() + d + FPS.length) % FPS.length),
                () -> { List<String> n = new ArrayList<>(); for (int v : FPS) n.add(v == 0 ? "OFF" : v + " FPS"); pickFrom("FRAME LIMIT", n, fpsIndex(), i -> { setFps(i); bump(fpsValue); }); });
        setFps(fpsIndex());
        toggleRow(pg, "FRAME PACING", "With a frame limit: every frame stays on the screen for the same time, as with V-sync on a PC (steadier motion). Off: each frame shows as soon as it is ready", "pacing", true);
        toggleRow(pg, "SCREEN SCALER", "The display stretches the game's picture to the screen, not the GPU (faster)", "scaler", true);
        toggleRow(pg, "RELAXED BARRIERS", "Fewer waits between draws on the GPU (faster; rare glitches)", "relaxed", true);
        toggleRow(pg, "FPS COUNTER", "The frame rate and frame time at the top of the screen", "hud", false);

        // CONTROLS
        pg = tabPages[2];
        toggleRow(pg, "ON-SCREEN GAMEPAD", "Sticks, buttons and triggers over the picture (a real gamepad works too)", "pad", true);

        // SYSTEM
        pg = tabPages[3];
        LinearLayout logRow = optionRow(pg, "LAST RUN", "The end of w3native/w3.log (and a Java failure): what happened, for bug reports");
        TextView show = arrow("SHOW  ▶");
        show.setOnClickListener(v -> showLastLog());
        logRow.addView(show);
        toggleRow(pg, "PROFILER", "Every 20 s the log gets the frame rate and where the game spends its time (costs a little speed)", "profile", false);
        toggleRow(pg, "FAST CORES ONLY", "Game threads stay off the slow CPU cores and the frame's threads go first (fewer stutters)", "bigcores", true);
        toggleRow(pg, "GPU STAGE TEST", "For one run: stand still in the world for 5 minutes; parts of the lighting vanish in turn and w3.log gets what each costs the GPU; w3shaders.log gets one frame and its shaders", "stagetest", false);
        toggleRow(pg, "GPU DIAGNOSTICS", "Turnip's performance warnings into w3native/mesa.log (slower; for bug reports)", "gpudiag", false);
        toggleRow(pg, "ONE CPU CORE", "Diagnosis: the whole game on one core (slow). If crashes stop with it, they come from threads", "onecore", false);

        statusText = label("", 10, GOLD, condensedBold, 0.15f);
        FrameLayout.LayoutParams slp = new FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM | Gravity.LEFT);
        slp.leftMargin = dp(30); slp.bottomMargin = dp(16);
        root.addView(statusText, slp);

        setContentView(root);
        selectTab(prefs.getInt("tab", 0), false);
        animateIn(left, panel);
    }

    void animateIn(LinearLayout left, View panel) {
        android.view.animation.DecelerateInterpolator di = new android.view.animation.DecelerateInterpolator(2f);
        for (int i = 0; i < left.getChildCount(); i++) {
            View c = left.getChildAt(i);
            c.setAlpha(0f);
            c.setTranslationX(-dp(40));
            c.animate().alpha(1f).translationX(0f).setStartDelay(80 + 55L * i).setDuration(450).setInterpolator(di).start();
        }
        panel.setAlpha(0f);
        panel.setTranslationX(dp(70));
        panel.animate().alpha(1f).translationX(0f).setStartDelay(160).setDuration(550).setInterpolator(di).start();
    }

    void selectTab(int i, boolean anim) {
        i = Math.max(0, Math.min(TABS.length - 1, i));
        int old = curTab;
        if (old == i) return;
        curTab = i;
        prefs.edit().putInt("tab", i).apply();
        for (int k = 0; k < TABS.length; k++) {
            tabLabels[k].setTextColor(k == i ? TEXT : TEXT_DIM);
            tabPages[k].setVisibility(k == i ? View.VISIBLE : View.GONE);
        }
        optScroll.scrollTo(0, 0);
        placeIndicator(anim);
        if (anim && old >= 0) {
            LinearLayout pg = tabPages[i];
            pg.setAlpha(0f);
            pg.setTranslationX(dp(old < i ? 28 : -28));
            pg.animate().alpha(1f).translationX(0f).setDuration(230).setInterpolator(new android.view.animation.DecelerateInterpolator()).start();
            tabLabels[i].performHapticFeedback(android.view.HapticFeedbackConstants.KEYBOARD_TAP);
        }
    }

    void placeIndicator(boolean anim) {
        if (curTab < 0 || tabIndicator == null) return;
        View tl = tabLabels[curTab];
        if (tl.getWidth() == 0) return;
        ViewGroup.LayoutParams lp = tabIndicator.getLayoutParams();
        if (lp.width != tl.getWidth()) { lp.width = tl.getWidth(); tabIndicator.setLayoutParams(lp); }
        if (anim) tabIndicator.animate().translationX(tl.getLeft()).setDuration(240).setInterpolator(new android.view.animation.DecelerateInterpolator()).start();
        else { tabIndicator.animate().cancel(); tabIndicator.setTranslationX(tl.getLeft()); }
    }

    void status(final String text, final int color) {
        runOnUiThread(() -> {
            if (!text.equals(statusText.getText().toString())) {
                statusText.setAlpha(0.2f);
                statusText.animate().alpha(1f).setDuration(200).start();
            }
            statusText.setText(text);
            statusText.setTextColor(color);
        });
    }

    LinearLayout.LayoutParams buttonLp() {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(dp(230), dp(42));
        lp.bottomMargin = dp(9);
        return lp;
    }

    TextView label(String s, float sp, int color, Typeface tf, float spacing) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        t.setTextColor(color);
        t.setTypeface(tf);
        t.setLetterSpacing(spacing);
        t.setIncludeFontPadding(false);
        return t;
    }

    TextView arrow(String s) {
        TextView t = label(s, 12, GOLD, condensedBold, 0f);
        t.setGravity(Gravity.CENTER);
        t.setPadding(dp(9), dp(5), dp(9), dp(5));
        t.setBackground(bevel(STEEL_LIGHT, STEEL, STEEL_EDGE, 0xff52565c, 0xff2e3135));
        pressable(t);
        return t;
    }

    TextView menuButton(String s, boolean primary) {
        TextView t = label(s, 16, TEXT, serifBold, 0.2f);
        t.setGravity(Gravity.CENTER_VERTICAL);
        t.setPadding(dp(20), 0, dp(14), 0);
        ButtonDrawable d = new ButtonDrawable(primary);
        t.setBackground(d);
        t.setClickable(true);
        d.setReady(true);
        pressable(t);
        return t;
    }

    void pressable(View v) {
        v.setOnTouchListener((x, e) -> {
            int a = e.getActionMasked();
            if (a == android.view.MotionEvent.ACTION_DOWN && x.isEnabled()) x.animate().scaleX(0.96f).scaleY(0.96f).setDuration(70).start();
            else if (a == android.view.MotionEvent.ACTION_UP || a == android.view.MotionEvent.ACTION_CANCEL) x.animate().scaleX(1f).scaleY(1f).setDuration(160).start();
            return false;
        });
    }

    StateListDrawable bevel(int top, int bottom, int edge, int topP, int bottomP) {
        GradientDrawable n = new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, new int[]{top, bottom});
        n.setStroke(dp(1), edge);
        GradientDrawable p = new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, new int[]{topP, bottomP});
        p.setStroke(dp(1), RED_GLOW);
        StateListDrawable d = new StateListDrawable();
        d.addState(new int[]{android.R.attr.state_pressed}, p);
        d.addState(new int[]{}, n);
        return d;
    }

    StateListDrawable rowBg() {
        StateListDrawable d = new StateListDrawable();
        GradientDrawable p = new GradientDrawable();
        p.setColor(0x22ffffff);
        d.addState(new int[]{android.R.attr.state_pressed}, p);
        d.addState(new int[]{}, new android.graphics.drawable.ColorDrawable(0));
        d.setExitFadeDuration(180);
        return d;
    }

    LinearLayout optionRow(LinearLayout parent, String name, String hint) {
        LinearLayout r = new LinearLayout(this);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setPadding(dp(4), dp(8), dp(4), dp(8));
        LinearLayout txt = new LinearLayout(this);
        txt.setOrientation(LinearLayout.VERTICAL);
        txt.addView(label(name, 12, TEXT, condensedBold, 0.1f));
        TextView h = label(hint, 9.5f, TEXT_DIM, condensed, 0f);
        h.setPadding(0, dp(2), dp(8), 0);
        txt.addView(h);
        r.addView(txt, new LinearLayout.LayoutParams(0, -2, 1f));
        parent.addView(r);
        View sep = new View(this);
        sep.setBackgroundColor(0x1effffff);
        parent.addView(sep, new LinearLayout.LayoutParams(-1, 1));
        return r;
    }

    // a value with arrows; the value itself opens the whole list
    TextView chooserRow(LinearLayout parent, String name, String hint, final java.util.function.IntConsumer step, final Runnable pick) {
        LinearLayout r = optionRow(parent, name, hint);
        LinearLayout sel = new LinearLayout(this);
        sel.setGravity(Gravity.CENTER_VERTICAL);
        TextView prev = arrow("◀"), next = arrow("▶");
        final TextView v = label("", 12, TEXT, condensedBold, 0.08f);
        v.setGravity(Gravity.CENTER);
        v.setMinWidth(dp(96));
        v.setMaxWidth(dp(150));
        v.setSingleLine(true);
        v.setEllipsize(android.text.TextUtils.TruncateAt.END);
        v.setPadding(dp(6), dp(5), dp(6), dp(5));
        v.setBackground(rowBg());
        v.setOnClickListener(x -> pick.run());
        prev.setOnClickListener(x -> { step.accept(-1); bump(v); });
        next.setOnClickListener(x -> { step.accept(1); bump(v); });
        sel.addView(prev); sel.addView(v); sel.addView(next);
        r.addView(sel);
        return v;
    }

    void bump(View v) {
        v.animate().cancel();
        v.setScaleX(0.86f); v.setScaleY(0.86f); v.setAlpha(0.4f);
        v.animate().scaleX(1f).scaleY(1f).alpha(1f).setDuration(180).start();
        v.performHapticFeedback(android.view.HapticFeedbackConstants.KEYBOARD_TAP);
    }

    void toggleRow(LinearLayout parent, String name, String hint, final String key, final boolean def) {
        LinearLayout r = optionRow(parent, name, hint);
        final SwitchView sw = new SwitchView(this, prefs.getBoolean(key, def));
        r.addView(sw, new LinearLayout.LayoutParams(dp(54), dp(26)));
        r.setClickable(true);
        r.setBackground(rowBg());
        r.setOnClickListener(v -> {
            boolean on = !prefs.getBoolean(key, def);
            prefs.edit().putBoolean(key, on).apply();
            sw.set(on, true);
            v.performHapticFeedback(android.view.HapticFeedbackConstants.KEYBOARD_TAP);
        });
    }

    void pickFrom(String title, final List<String> items, int checked, final java.util.function.IntConsumer onPick) {
        if (items.isEmpty()) return;
        new AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                .setTitle(title)
                .setSingleChoiceItems(items.toArray(new String[0]), checked, (dlg, which) -> { dlg.dismiss(); onPick.accept(which); })
                .setNegativeButton("CANCEL", null)
                .show();
    }

    // ---------------------------------------------------------------- languages
    // the game's codes (file names) with the names people know them by
    static String langName(String code) {
        switch (code.toUpperCase(Locale.ROOT)) {
            case "EN": return "English";
            case "RU": return "Русский";
            case "PL": return "Polski";
            case "DE": return "Deutsch";
            case "FR": return "Français";
            case "IT": return "Italiano";
            case "ES": return "Español";
            case "ESMX": return "Español (México)";
            case "BR": return "Português (Brasil)";
            case "CZ": return "Čeština";
            case "HU": return "Magyar";
            case "TR": return "Türkçe";
            case "JP": return "日本語";
            case "KR": return "한국어";
            case "ZH": return "中文";
            case "AR": return "العربية";
            default: return code.toUpperCase(Locale.ROOT);
        }
    }

    // the languages installed: <game>/content/content0/<xx>.w3strings (text) and <xx>pc.w3speech (voices)
    static List<String> languages(String game, String suffix) {
        List<String> out = new ArrayList<>();
        File c0 = findChild(new File(game), "content/content0");
        File[] fs = c0 == null ? null : c0.listFiles();
        if (fs != null) for (File f : fs) {
            String n = f.getName().toLowerCase(Locale.ROOT);
            if (n.endsWith(suffix) && n.length() > suffix.length()) out.add(n.substring(0, n.length() - suffix.length()).toUpperCase(Locale.ROOT));
        }
        Collections.sort(out);
        return out;
    }

    // a saved choice that is not installed falls back to the phone's language, then English, then the first
    String chosen(List<String> langs, String key) {
        String cur = prefs.getString(key, "");
        if (langs.contains(cur)) return cur;
        String sys = Locale.getDefault().getLanguage().toUpperCase(Locale.ROOT);
        if (key.equals("speech")) { String t = prefs.getString("lang", ""); if (langs.contains(t)) return t; }
        if (langs.contains(sys)) return sys;
        if (langs.contains("EN")) return "EN";
        return langs.isEmpty() ? "" : langs.get(0);
    }

    void showLang(List<String> langs, String key, TextView v) {
        String c = chosen(langs, key);
        v.setText(c.isEmpty() ? "—" : langName(c));
    }

    void stepLang(List<String> langs, String key, int d, TextView v) {
        if (langs.isEmpty()) return;
        int i = langs.indexOf(chosen(langs, key));
        i = ((i < 0 ? 0 : i) + d + langs.size()) % langs.size();
        prefs.edit().putString(key, langs.get(i)).apply();
        showLang(langs, key, v);
        if (key.equals("lang")) showLang(speechLangs, "speech", speechValue);
    }

    void pickLang(String title, List<String> langs, String key, TextView v) {
        List<String> names = new ArrayList<>();
        for (String l : langs) names.add(langName(l));
        pickFrom(title, names, langs.indexOf(chosen(langs, key)), i -> {
            prefs.edit().putString(key, langs.get(i)).apply();
            showLang(langs, key, v);
            bump(v);
        });
    }

    // ---------------------------------------------------------------- resolutions
    // as on a PC: the screen's own and the common heights below it, at the screen's shape
    void buildResolutions() {
        resolutions.clear();
        android.util.DisplayMetrics m = new android.util.DisplayMetrics();
        getWindowManager().getDefaultDisplay().getRealMetrics(m);
        int w = Math.max(m.widthPixels, m.heightPixels), h = Math.min(m.widthPixels, m.heightPixels);
        resolutions.add(new int[]{w, h});
        int[] heights = {1440, 1200, 1080, 1000, 900, 864, 810, 768, 720, 648, 600, 576, 540, 480};
        for (int hh : heights) {
            if (hh >= h) continue;
            int ww = (int) Math.round((double) w * hh / h) & ~1;
            resolutions.add(new int[]{ww, hh});
        }
    }

    String resLabel(int[] r) { return r[0] + " × " + r[1]; }

    int resIndex() {
        String s = prefs.getString("res", "");
        for (int i = 0; i < resolutions.size(); i++) if ((resolutions.get(i)[0] + "x" + resolutions.get(i)[1]).equals(s)) return i;
        return 0;
    }

    void showRes() {
        if (resolutions.isEmpty()) return;
        int i = resIndex();
        resValue.setText(resLabel(resolutions.get(i)));
    }

    void setRes(int i) {
        int[] r = resolutions.get(i);
        prefs.edit().putString("res", i == 0 ? "" : r[0] + "x" + r[1]).apply();
        showRes();
    }

    static final int[] FPS = { 0, 30, 40, 45, 60 };
    TextView fpsValue;
    int fpsIndex() { int v = prefs.getInt("fpslimit", 0); for (int i = 0; i < FPS.length; i++) if (FPS[i] == v) return i; return 0; }
    void setFps(int i) { prefs.edit().putInt("fpslimit", FPS[i]).apply(); fpsValue.setText(FPS[i] == 0 ? "OFF" : FPS[i] + " FPS"); }

    static final String[] GPU_MODES = { "AUTO", "GMEM", "SYSMEM", "MEASURED" };
    static final String[] TEX = { "HIGH", "MEDIUM", "LOW" };
    static final String[] WORLD = { "100%", "85%", "75%", "65%", "50%" };
    static final int[] WORLD_PCT = { 100, 85, 75, 65, 50 };
    static final String[] LOAD = { "AS IN GAME", "LIGHT", "MINIMUM" };
    TextView loadValue;
    void setLoad(int i) { prefs.edit().putInt("renderload", i).apply(); loadValue.setText(LOAD[Math.max(0, Math.min(LOAD.length - 1, i))]); }
    TextView worldValue;
    void setWorld(int i) { prefs.edit().putInt("world", i).apply(); worldValue.setText(WORLD[Math.max(0, Math.min(WORLD.length - 1, i))]); }
    static final String[] TESS = { "AS IN GAME", "MEDIUM", "LOW", "OFF" };
    TextView tessValue;
    void setTess(int i) { prefs.edit().putInt("tess", i).apply(); tessValue.setText(TESS[Math.max(0, Math.min(TESS.length - 1, i))]); }
    TextView texValue;
    void setTex(int i) { prefs.edit().putInt("texdetail", i).apply(); texValue.setText(TEX[Math.max(0, Math.min(2, i))]); }
    TextView gpuModeValue;
    void setGpuMode(int i) { prefs.edit().putInt("gpumode", i).apply(); gpuModeValue.setText(GPU_MODES[Math.max(0, Math.min(GPU_MODES.length - 1, i))]); }

    static final String[] QUALITY = { "AS IN GAME", "MINIMUM", "LOW", "MEDIUM", "MOBILE (LOWEST)" };
    TextView qualityValue;
    void showQuality() { qualityValue.setText(QUALITY[Math.max(0, Math.min(QUALITY.length - 1, prefs.getInt("quality", 0)))]); }
    void setQuality(int i) { prefs.edit().putInt("quality", i).apply(); showQuality(); }
    void stepQuality(int d) { setQuality((prefs.getInt("quality", 0) + d + QUALITY.length) % QUALITY.length); }

    void stepRes(int d) { if (!resolutions.isEmpty()) setRes((resIndex() + d + resolutions.size()) % resolutions.size()); }

    void pickRes() {
        List<String> names = new ArrayList<>();
        for (int i = 0; i < resolutions.size(); i++) names.add(resLabel(resolutions.get(i)) + (i == 0 ? "   (screen)" : ""));
        pickFrom("RESOLUTION", names, resIndex(), i -> { setRes(i); bump(resValue); });
    }

    // ---------------------------------------------------------------- the game folder
    static File findChild(File dir, String rel) {
        File cur = dir;
        for (String part : rel.split("/")) {
            if (cur == null || !cur.isDirectory()) return null;
            File exact = new File(cur, part);
            if (exact.exists()) { cur = exact; continue; }
            File found = null;
            String[] names = cur.list();
            if (names != null) for (String n : names) if (n.equalsIgnoreCase(part)) { found = new File(cur, n); break; }
            cur = found;
        }
        return cur != null && cur.exists() ? cur : null;
    }

    static boolean isGame(String p) { return !p.isEmpty() && findChild(new File(p), "bin/x64/witcher3.exe") != null; }

    void refreshGame() {
        buildResolutions();
        textLangs = languages(gamePath, ".w3strings");
        speechLangs = languages(gamePath, "pc.w3speech");
        showLang(textLangs, "lang", textValue);
        showLang(speechLangs, "speech", speechValue);
        showRes();
        File d = findDriver(gamePath);
        driverValue.setText(d != null ? d.getName() : "NOT FOUND");
        driverValue.setTextColor(d != null ? GOLD : RED_GLOW);
        boolean ok = isGame(gamePath);
        gameText.setText(gamePath.isEmpty() ? "NO GAME FOLDER" : gamePath);
        gameText.setTextColor(ok ? TEXT_DIM : RED_GLOW);
        playButton.setEnabled(ok);
        if (ok && d == null) status("TURNIP DRIVER REQUIRED: PUT IT INTO <GAME FOLDER>/W3NATIVE/DRIVER", RED_GLOW);
        playButton.setAlpha(ok ? 1f : 0.45f);
    }

    void chooseFolder() {
        List<String> items = new ArrayList<>();
        items.add("SEARCH THE PHONE");
        items.add("CHOOSE A FOLDER");
        pickFrom("GAME FOLDER", items, -1, i -> { if (i == 0) scan(true); else pickFolder(); });
    }

    void search(File dir, int depth, List<File> out) {
        if (out.size() >= 8 || dir == null || !dir.isDirectory()) return;
        if (findChild(dir, "bin/x64/witcher3.exe") != null) { out.add(dir); return; }
        if (depth == 0) return;
        File[] kids = dir.listFiles();
        if (kids == null) return;
        for (File k : kids) {
            String n = k.getName();
            if (!k.isDirectory() || n.startsWith(".") || n.equals("Android") || n.equalsIgnoreCase("DCIM")) continue;
            search(k, depth - 1, out);
        }
    }

    void scan(boolean verbose) {
        scanned = true;
        status("SEARCHING FOR THE GAME...", GOLD);
        backdrop.setIndeterminate(true);
        new Thread(() -> {
            List<File> found = new ArrayList<>();
            List<File> roots = new ArrayList<>();
            roots.add(Environment.getExternalStorageDirectory());
            File[] vols = new File("/storage").listFiles();
            if (vols != null) for (File v : vols) if (!v.getName().equals("emulated") && !v.getName().equals("self") && v.canRead()) roots.add(v);
            for (File r : roots) search(r, 4, found);
            runOnUiThread(() -> {
                backdrop.setIndeterminate(false);
                if (found.isEmpty()) { status("THE GAME WAS NOT FOUND: CHOOSE ITS FOLDER (WITH BIN AND CONTENT)", RED_GLOW); return; }
                if (found.size() == 1 || !verbose) { setGame(found.get(0).getPath()); return; }
                List<String> names = new ArrayList<>();
                for (File f : found) names.add(f.getPath());
                pickFrom("GAME FOLDER", names, -1, i -> setGame(found.get(i).getPath()));
            });
        }).start();
    }

    void setGame(String p) {
        while (p.endsWith("/")) p = p.substring(0, p.length() - 1);
        gamePath = p;
        prefs.edit().putString("game", p).apply();
        refreshGame();
        status(isGame(p) ? "GAME FOUND" : "BIN/X64/WITCHER3.EXE IS NOT IN THIS FOLDER", isGame(p) ? GOLD : RED_GLOW);
    }

    void pickFolder() {
        try {
            startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), PICK_FOLDER);
        } catch (Exception e) {
            status("NO FOLDER PICKER ON THIS PHONE", RED_GLOW);
        }
    }

    // a tree URI of the system picker -> a file path ("primary:Witcher 3" -> /storage/emulated/0/Witcher 3)
    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request != PICK_FOLDER || result != RESULT_OK || data == null || data.getData() == null) return;
        String doc = DocumentsContract.getTreeDocumentId(data.getData());
        int colon = doc.indexOf(':');
        String vol = colon >= 0 ? doc.substring(0, colon) : doc, rel = colon >= 0 ? doc.substring(colon + 1) : "";
        String base = vol.equalsIgnoreCase("primary") ? Environment.getExternalStorageDirectory().getPath() : "/storage/" + vol;
        setGame(rel.isEmpty() ? base : base + "/" + rel);
    }

    // ---------------------------------------------------------------- the Vulkan driver
    // a Turnip driver the user put into <game>/w3native/driver/: an adrenotools .zip or the .so itself
    static File findDriver(String game) {
        File[] fs = new File(game, "w3native/driver").listFiles();
        if (fs == null) return null;
        File zip = null, so = null;
        for (File f : fs) {
            String n = f.getName().toLowerCase(Locale.ROOT);
            if (n.endsWith(".so") && so == null) so = f;
            if (n.endsWith(".zip") && zip == null) zip = f;
        }
        return so != null ? so : zip;
    }

    // the driver must be loaded from the app's own storage (dlopen refuses /sdcard): copy (or unpack) it there
    String installDriver(File src) throws java.io.IOException {
        File dir = new File(getFilesDir(), "driver");
        File[] old = dir.listFiles();
        if (old != null) for (File f : old) f.delete();
        dir.mkdirs();
        if (src.getName().toLowerCase(Locale.ROOT).endsWith(".so")) {
            File dst = new File(dir, src.getName());
            copy(new java.io.FileInputStream(src), dst);
            return dst.getPath();
        }
        String lib = null;
        try (java.util.zip.ZipFile z = new java.util.zip.ZipFile(src)) {
            java.util.zip.ZipEntry meta = z.getEntry("meta.json");
            if (meta != null) {
                String json = new String(readAll(z.getInputStream(meta)), "UTF-8");
                java.util.regex.Matcher m = java.util.regex.Pattern.compile("\"libraryName\"\\s*:\\s*\"([^\"]+)\"").matcher(json);
                if (m.find()) lib = m.group(1);
            }
            java.util.Enumeration<? extends java.util.zip.ZipEntry> en = z.entries();
            while (en.hasMoreElements()) {
                java.util.zip.ZipEntry e = en.nextElement();
                String n = e.getName();
                if (e.isDirectory() || !n.endsWith(".so")) continue;
                String base = n.substring(n.lastIndexOf('/') + 1);
                copy(z.getInputStream(e), new File(dir, base));
                if (lib == null) lib = base;
            }
        }
        if (lib == null) throw new java.io.IOException("no .so in " + src.getName());
        return new File(dir, lib).getPath();
    }

    static byte[] readAll(java.io.InputStream in) throws java.io.IOException {
        java.io.ByteArrayOutputStream o = new java.io.ByteArrayOutputStream();
        byte[] b = new byte[65536];
        int n;
        while ((n = in.read(b)) > 0) o.write(b, 0, n);
        in.close();
        return o.toByteArray();
    }

    static void copy(java.io.InputStream in, File dst) throws java.io.IOException {
        try (java.io.OutputStream o = new java.io.FileOutputStream(dst)) {
            byte[] b = new byte[65536];
            int n;
            while ((n = in.read(b)) > 0) o.write(b, 0, n);
        } finally {
            in.close();
        }
    }

    // ---------------------------------------------------------------- the last run's log
    static String tail(File f, int maxBytes) {
        if (f == null || !f.isFile()) return null;
        try (java.io.RandomAccessFile r = new java.io.RandomAccessFile(f, "r")) {
            long n = r.length(), from = Math.max(0, n - maxBytes);
            byte[] b = new byte[(int) (n - from)];
            r.seek(from);
            r.readFully(b);
            return new String(b, "UTF-8");
        } catch (Exception e) {
            return null;
        }
    }

    void showLastLog() {
        StringBuilder s = new StringBuilder();
        String j = tail(new File(gamePath, "w3native/java_crash.txt"), 4000);
        if (j != null) s.append("Java:\n").append(j).append("\n");
        String w = tail(new File(gamePath, "w3native/w3.log"), 8000);
        if (w != null) s.append(w);
        TextView t = label(s.length() == 0 ? "No log yet." : s.toString(), 10, TEXT, Typeface.MONOSPACE, 0f);
        t.setTextIsSelectable(true);
        t.setPadding(dp(16), dp(8), dp(16), dp(8));
        ScrollView sv = new ScrollView(this);
        sv.addView(t);
        sv.post(() -> sv.fullScroll(View.FOCUS_DOWN));
        new AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                .setTitle("LAST RUN")
                .setView(sv)
                .setPositiveButton("CLOSE", null)
                .show();
    }

    // ---------------------------------------------------------------- Turnip is required
    // The game runs on DXVK, which needs Vulkan features (shaderInt64 and more) the stock Qualcomm driver lacks:
    // without Turnip it does not start. Shown at PLAY when no driver is found or USE TURNIP is off.
    boolean turnipWarned = false;
    void turnipNotice(boolean missing) {
        TextView t = new TextView(this);
        t.setTextColor(TEXT);
        t.setTextSize(14);
        t.setPadding(dp(20), dp(12), dp(20), dp(4));
        t.setText((missing ? "No Turnip driver was found.\n\n" : "USE TURNIP is off.\n\n")
            + "Witcher 3 Native needs the Turnip Vulkan driver (Mesa, for Adreno GPUs). The phone's own Qualcomm driver "
            + "lacks features DXVK requires, and the game will not start with it.\n\n"
            + "1. Download a Turnip build for your Adreno (an adrenotools .zip, or libvulkan_freedreno.so).\n"
            + "2. Put it into:\n   " + gamePath + "/w3native/driver/\n"
            + "3. Keep GRAPHICS \u25b8 USE TURNIP on.\n\n"
            + "Snapdragon (Adreno 6xx/7xx) only.");
        new AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
            .setTitle("TURNIP DRIVER REQUIRED")
            .setView(t)
            .setPositiveButton("OK", null)
            .setNegativeButton("PLAY ANYWAY", (d, w) -> { turnipWarned = true; play(); })
            .show();
    }

    // ---------------------------------------------------------------- PLAY
    void play() {
        if (!isGame(gamePath)) { status("BIN/X64/WITCHER3.EXE NOT FOUND IN " + gamePath.toUpperCase(Locale.ROOT), RED_GLOW); return; }
        if (findChild(new File(gamePath), "bin/x64/PhysX3Common_x64.dll") == null) { status("BIN/X64/PHYSX3COMMON_X64.DLL NOT FOUND", RED_GLOW); return; }
        new File(gamePath, "w3native/java_crash.txt").delete();
        File drv = findDriver(gamePath);
        if ((drv == null || !prefs.getBoolean("turnip", true)) && !turnipWarned) { turnipNotice(drv == null); return; }
        Intent i = new Intent(this, GameActivity.class);
        if (drv != null && prefs.getBoolean("turnip", true)) {
            try {
                i.putExtra("driver", installDriver(drv));
            } catch (Exception e) {
                status("DRIVER " + drv.getName() + ": " + e, RED_GLOW);
                return;
            }
        }
        i.putExtra("pad", prefs.getBoolean("pad", true));
        i.putExtra("video", prefs.getBoolean("video", true));
        i.putExtra("onecore", prefs.getBoolean("onecore", false));
        i.putExtra("profile", prefs.getBoolean("profile", false));
        i.putExtra("hud", prefs.getBoolean("hud", false));
        i.putExtra("relaxed", prefs.getBoolean("relaxed", true));
        i.putExtra("quality", prefs.getInt("quality", 0));
        i.putExtra("gpumode", prefs.getInt("gpumode", 0));
        i.putExtra("texdetail", prefs.getInt("texdetail", 0));
        i.putExtra("tess", prefs.getInt("tess", 0));
        i.putExtra("worldscale", WORLD_PCT[Math.max(0, Math.min(WORLD_PCT.length - 1, prefs.getInt("world", 0)))]);
        i.putExtra("renderload", prefs.getInt("renderload", 0));
        i.putExtra("lightground", prefs.getBoolean("lightground", true));
        i.putExtra("stagetest", prefs.getBoolean("stagetest", false));
        i.putExtra("scaler", prefs.getBoolean("scaler", true));
        i.putExtra("fpslimit", prefs.getInt("fpslimit", 0));
        i.putExtra("bigcores", prefs.getBoolean("bigcores", true));
        i.putExtra("pacing", prefs.getBoolean("pacing", true));
        i.putExtra("gpudiag", prefs.getBoolean("gpudiag", false));
        i.putExtra("lang", chosen(textLangs, "lang"));
        i.putExtra("speech", chosen(speechLangs, "speech"));
        i.putExtra("res", prefs.getString("res", ""));
        i.putExtra("game", gamePath);
        i.putExtra("data", gamePath + "/w3native");
        startActivity(i);
    }

    // ---------------------------------------------------------------- drawing
    // A night over a misty forest: a cold moon, fog banks drifting, ash and sparks rising, two lines of pines; a thin
    // red line at the bottom doubles as the progress bar. About 30 frames a second while the launcher is in front.
    class Backdrop extends View {
        final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG), ember = new Paint(Paint.ANTI_ALIAS_FLAG);
        final Paint[] fog = new Paint[7];
        final float[] fogX = new float[7], fogY = new float[7], fogR = new float[7], fogS = new float[7], fogPh = new float[7];
        static final int EMBERS = 40;
        final float[] ex = new float[EMBERS], ey = new float[EMBERS], evx = new float[EMBERS], evy = new float[EMBERS], elife = new float[EMBERS], emax = new float[EMBERS], esz = new float[EMBERS];
        final java.util.Random rnd = new java.util.Random(7);
        Shader base, moon, vignette;
        Path far, near;
        boolean indeterminate, running = true;
        long t0 = System.currentTimeMillis(), last;

        Backdrop(Context c) { super(c); }
        void setIndeterminate(boolean on) { indeterminate = on; invalidate(); }
        void setRunning(boolean on) { running = on; last = 0; if (on) invalidate(); }

        Path pines(int w, int h, float baseY, float hMin, float hMax, long seed) {
            java.util.Random r = new java.util.Random(seed);
            Path path = new Path();
            path.moveTo(0, h);
            path.lineTo(0, baseY);
            float x = 0;
            while (x < w) {
                float tw = dp(14) + r.nextFloat() * dp(26), th = hMin + r.nextFloat() * (hMax - hMin);
                path.lineTo(x, baseY);
                // a pine: three stacked triangles
                path.lineTo(x + tw * 0.15f, baseY - th * 0.35f); path.lineTo(x + tw * 0.05f, baseY - th * 0.35f);
                path.lineTo(x + tw * 0.3f, baseY - th * 0.7f); path.lineTo(x + tw * 0.2f, baseY - th * 0.7f);
                path.lineTo(x + tw * 0.5f, baseY - th);
                path.lineTo(x + tw * 0.8f, baseY - th * 0.7f); path.lineTo(x + tw * 0.7f, baseY - th * 0.7f);
                path.lineTo(x + tw * 0.95f, baseY - th * 0.35f); path.lineTo(x + tw * 0.85f, baseY - th * 0.35f);
                path.lineTo(x + tw, baseY);
                x += tw * (0.55f + r.nextFloat() * 0.5f);
            }
            path.lineTo(w, baseY);
            path.lineTo(w, h);
            path.close();
            return path;
        }

        @Override
        protected void onSizeChanged(int w, int h, int ow, int oh) {
            base = new LinearGradient(0, 0, 0, h, new int[]{0xff0b0f14, 0xff11161b, 0xff050607}, new float[]{0f, 0.6f, 1f}, Shader.TileMode.CLAMP);
            moon = new RadialGradient(w * 0.72f, h * 0.24f, Math.max(w, h) * 0.32f, new int[]{0x55b8c4cc, 0x1a6f7c86, 0x00000000}, new float[]{0f, 0.18f, 1f}, Shader.TileMode.CLAMP);
            vignette = new RadialGradient(w * 0.5f, h * 0.5f, Math.max(w, h) * 0.75f, new int[]{0x00000000, 0x00000000, 0xc0000000}, new float[]{0f, 0.5f, 1f}, Shader.TileMode.CLAMP);
            far = pines(w, h, h * 0.86f, h * 0.18f, h * 0.32f, 11);
            near = pines(w, h, h * 0.97f, h * 0.26f, h * 0.48f, 23);
            int[] cols = {0x22a7b0b8, 0x1a8e979e, 0x16b9c1c6, 0x14707a82, 0x1ea0a8ae, 0x12c4c8cc, 0x10808a92};
            for (int i = 0; i < fog.length; i++) {
                fogR[i] = Math.max(w, h) * (0.2f + 0.12f * rnd.nextFloat());
                fogX[i] = w * rnd.nextFloat();
                fogY[i] = h * (0.55f + 0.4f * rnd.nextFloat());
                fogS[i] = 0.000015f + 0.00002f * rnd.nextFloat();
                fogPh[i] = rnd.nextFloat() * 6.28f;
                fog[i] = new Paint(Paint.ANTI_ALIAS_FLAG);
                fog[i].setShader(new RadialGradient(0, 0, fogR[i], cols[i], 0x00000000, Shader.TileMode.CLAMP));
            }
            for (int i = 0; i < EMBERS; i++) spawnEmber(i, w, h, true);
        }

        void spawnEmber(int i, int w, int h, boolean anywhere) {
            ex[i] = rnd.nextFloat() * w;
            ey[i] = anywhere ? rnd.nextFloat() * h : h + dp(4);
            evx[i] = (rnd.nextFloat() - 0.3f) * dp(16);
            evy[i] = -(dp(10) + rnd.nextFloat() * dp(26));
            emax[i] = 4f + rnd.nextFloat() * 6f;
            elife[i] = anywhere ? rnd.nextFloat() * emax[i] : 0f;
            esz[i] = dp(0.8f) + rnd.nextFloat() * dp(1.6f);
        }

        @Override
        protected void onDraw(Canvas c) {
            int w = getWidth(), h = getHeight();
            if (base == null) return;
            long now = System.currentTimeMillis(), t = now - t0;
            float dt = last == 0 ? 0f : Math.min(0.1f, (now - last) / 1000f);
            last = now;
            p.setShader(base); c.drawRect(0, 0, w, h, p);
            p.setShader(moon); c.drawRect(0, 0, w, h, p);
            p.setShader(null);
            p.setColor(0xffcfd6da);
            c.drawCircle(w * 0.72f, h * 0.24f, dp(16), p);
            p.setColor(0x1a000000);
            c.drawCircle(w * 0.72f + dp(4), h * 0.24f - dp(3), dp(4), p);
            p.setColor(0xff0e1317);
            c.drawPath(far, p);
            // fog drifting between the tree lines
            for (int i = 0; i < fog.length; i++) {
                float a = t * fogS[i] + fogPh[i];
                float x = (fogX[i] + t * fogS[i] * w * 2f) % (w + fogR[i] * 2) - fogR[i], y = fogY[i] + (float) Math.sin(a) * h * 0.03f;
                c.save(); c.translate(x, y); c.drawCircle(0, 0, fogR[i], fog[i]); c.restore();
            }
            p.setColor(0xff07090b);
            c.drawPath(near, p);
            // sparks rising, red and gold, fading out
            for (int i = 0; i < EMBERS; i++) {
                elife[i] += dt;
                if (elife[i] >= emax[i] || ey[i] < -dp(10)) { spawnEmber(i, w, h, false); continue; }
                ex[i] += (evx[i] + (float) Math.sin((t * 0.0015) + i) * dp(5)) * dt;
                ey[i] += evy[i] * dt;
                float k = elife[i] / emax[i], fade = k < 0.15f ? k / 0.15f : 1f - (k - 0.15f) / 0.85f;
                int al = (int) (200 * Math.max(0f, fade));
                ember.setColor((al << 24) | (i % 3 == 0 ? 0xe8c070 : 0xd04020));
                c.drawCircle(ex[i], ey[i], esz[i], ember);
            }
            p.setShader(vignette); c.drawRect(0, 0, w, h, p);
            p.setShader(null);
            // the bottom line: red, a moving bright part while searching
            int bh = dp(3);
            p.setColor(RED_DARK);
            c.drawRect(0, h - bh, w, h, p);
            if (indeterminate) {
                float span = w * 0.25f, pos = (t / 3f) % (w + span);
                p.setShader(new LinearGradient(pos - span, 0, pos, 0, 0x00e0383a, 0xffe0383a, Shader.TileMode.CLAMP));
                c.drawRect(pos - span, h - bh, pos, h, p);
                p.setShader(null);
            }
            if (running || indeterminate) postInvalidateDelayed(33);
        }
    }

    // dark steel panel, cut corners, a red notch and a thin gold inner line
    class PanelDrawable extends android.graphics.drawable.Drawable {
        final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);

        @Override
        public void draw(Canvas c) {
            android.graphics.Rect b = getBounds();
            float cut = dp(16);
            Path path = new Path();
            path.moveTo(b.left + cut, b.top); path.lineTo(b.right - cut, b.top); path.lineTo(b.right, b.top + cut);
            path.lineTo(b.right, b.bottom - cut); path.lineTo(b.right - cut, b.bottom); path.lineTo(b.left + cut, b.bottom);
            path.lineTo(b.left, b.bottom - cut); path.lineTo(b.left, b.top + cut); path.close();
            p.setStyle(Paint.Style.FILL);
            p.setShader(new LinearGradient(0, b.top, 0, b.bottom, 0xe61b1e21, 0xe60c0d0f, Shader.TileMode.CLAMP));
            c.drawPath(path, p);
            p.setShader(null);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(dp(1.5f));
            p.setColor(STEEL_EDGE);
            c.drawPath(path, p);
            p.setStrokeWidth(dp(0.8f));
            p.setColor(0x55cfa75a);
            c.save();
            c.scale((b.width() - dp(10)) / (float) b.width(), (b.height() - dp(10)) / (float) b.height(), b.centerX(), b.centerY());
            c.drawPath(path, p);
            c.restore();
            p.setStyle(Paint.Style.FILL);
            p.setColor(RED);
            Path notch = new Path();
            notch.moveTo(b.left, b.top + cut); notch.lineTo(b.left + cut, b.top); notch.lineTo(b.left + cut + dp(6), b.top);
            notch.lineTo(b.left, b.top + cut + dp(6)); notch.close();
            c.drawPath(notch, p);
        }

        @Override public void setAlpha(int a) {}
        @Override public void setColorFilter(android.graphics.ColorFilter f) {}
        @Override public int getOpacity() { return android.graphics.PixelFormat.TRANSLUCENT; }
    }

    // a blade-like button; PLAY glows softly and a gleam runs across it
    class ButtonDrawable extends android.graphics.drawable.Drawable {
        final boolean primary;
        boolean pressed, disabled;
        float pulse, shine = -1f;
        android.animation.ValueAnimator anim;
        final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        ButtonDrawable(boolean primary) { this.primary = primary; }

        void setReady(boolean on) {
            disabled = !on;
            if (on && primary && anim == null) {
                anim = android.animation.ValueAnimator.ofFloat(0f, 1f);
                anim.setDuration(2800);
                anim.setRepeatCount(android.animation.ValueAnimator.INFINITE);
                anim.addUpdateListener(a -> {
                    float f = (float) a.getAnimatedValue();
                    pulse = 0.5f - 0.5f * (float) Math.cos(f * Math.PI * 2);
                    shine = f < 0.4f ? f / 0.4f : -1f;
                    invalidateSelf();
                });
                anim.start();
            }
            invalidateSelf();
        }

        @Override public boolean isStateful() { return true; }

        @Override
        protected boolean onStateChange(int[] state) {
            boolean pr = false;
            for (int s : state) if (s == android.R.attr.state_pressed) pr = true;
            if (pr != pressed) { pressed = pr; invalidateSelf(); return true; }
            return false;
        }

        @Override
        public void draw(Canvas c) {
            android.graphics.Rect b = getBounds();
            float sl = dp(16);
            Path path = new Path();
            path.moveTo(b.left, b.top); path.lineTo(b.right - sl, b.top); path.lineTo(b.right, b.top + b.height() / 2f);
            path.lineTo(b.right - sl, b.bottom); path.lineTo(b.left, b.bottom); path.close();
            int top, bot, edge;
            if (primary) { top = pressed ? 0xffc82a2c : RED; bot = pressed ? RED : RED_DARK; edge = blend(0xffd46a5a, 0xffe8c87a, pulse); }
            else { top = pressed ? 0xff50555b : STEEL_LIGHT; bot = pressed ? STEEL_LIGHT : STEEL; edge = pressed ? RED_GLOW : STEEL_EDGE; }
            p.setStyle(Paint.Style.FILL);
            p.setShader(new LinearGradient(0, b.top, 0, b.bottom, top, bot, Shader.TileMode.CLAMP));
            c.drawPath(path, p);
            p.setShader(null);
            if (shine >= 0f) {
                float x = b.left - b.height() + (b.width() + b.height() * 2) * shine;
                c.save(); c.clipPath(path);
                p.setShader(new LinearGradient(x - b.height(), 0, x + b.height(), 0, new int[]{0x00ffffff, 0x45ffffff, 0x00ffffff}, null, Shader.TileMode.CLAMP));
                c.drawRect(b, p);
                p.setShader(null);
                c.restore();
            }
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(dp(1.4f) + (primary ? dp(0.8f) * pulse : 0f));
            p.setColor(edge);
            c.drawPath(path, p);
            p.setStyle(Paint.Style.FILL);
            p.setColor(primary ? GOLD : RED);
            c.drawRect(b.left, b.top, b.left + dp(4), b.bottom, p);
        }

        @Override public void setAlpha(int a) {}
        @Override public void setColorFilter(android.graphics.ColorFilter f) {}
        @Override public int getOpacity() { return android.graphics.PixelFormat.TRANSLUCENT; }
    }

    static int blend(int a, int b, float k) {
        k = Math.max(0f, Math.min(1f, k));
        int ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255, aa = (a >>> 24);
        int br = (b >> 16) & 255, bg = (b >> 8) & 255, bb = b & 255, ba = (b >>> 24);
        return ((int) (aa + (ba - aa) * k) << 24) | ((int) (ar + (br - ar) * k) << 16) | ((int) (ag + (bg - ag) * k) << 8) | (int) (ab + (bb - ab) * k);
    }

    // on/off: a steel track turning red, a silver knob sliding over
    class SwitchView extends View {
        boolean on;
        float pos;
        android.animation.ValueAnimator anim;
        final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        final android.graphics.RectF r = new android.graphics.RectF();

        SwitchView(Context c, boolean on) { super(c); this.on = on; pos = on ? 1f : 0f; }

        void set(boolean v, boolean animate) {
            on = v;
            if (anim != null) anim.cancel();
            if (!animate) { pos = v ? 1f : 0f; invalidate(); return; }
            anim = android.animation.ValueAnimator.ofFloat(pos, v ? 1f : 0f);
            anim.setDuration(170);
            anim.setInterpolator(new android.view.animation.DecelerateInterpolator());
            anim.addUpdateListener(a -> { pos = (float) a.getAnimatedValue(); invalidate(); });
            anim.start();
        }

        @Override
        protected void onDraw(Canvas c) {
            float w = getWidth(), h = getHeight(), in = dp(1);
            r.set(in, in + dp(2), w - in, h - in - dp(2));
            float rad = dp(3);
            p.setStyle(Paint.Style.FILL);
            p.setShader(new LinearGradient(0, r.top, 0, r.bottom, blend(STEEL, RED, pos), blend(0xff17191b, RED_DARK, pos), Shader.TileMode.CLAMP));
            c.drawRoundRect(r, rad, rad, p);
            p.setShader(null);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(dp(1));
            p.setColor(blend(STEEL_EDGE, 0xffe06a5e, pos));
            c.drawRoundRect(r, rad, rad, p);
            p.setStyle(Paint.Style.FILL);
            p.setTypeface(condensedBold);
            p.setTextSize(dp(9));
            p.setTextAlign(Paint.Align.CENTER);
            float kw = h - dp(2);
            float kx = r.left + (r.width() - kw) * pos;
            p.setColor(blend(0x00ffffff, TEXT, pos));
            c.drawText("ON", r.left + (r.width() - kw) / 2f, h / 2f + dp(3), p);
            p.setColor(blend(TEXT_DIM, 0x00ffffff, pos));
            c.drawText("OFF", r.right - (r.width() - kw) / 2f, h / 2f + dp(3), p);
            r.set(kx + dp(1), dp(1), kx + kw - dp(1), h - dp(1));
            p.setShader(new LinearGradient(0, r.top, 0, r.bottom, 0xffdcdcd6, 0xff8e928f, Shader.TileMode.CLAMP));
            c.drawRoundRect(r, rad, rad, p);
            p.setShader(null);
            p.setColor(blend(0xff3a3f45, GOLD, pos));
            c.drawRect(r.centerX() - dp(1), r.top + dp(5), r.centerX() + dp(1), r.bottom - dp(5), p);
        }
    }
}

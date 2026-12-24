package org.w3native;

import org.libsdl.app.SDLActivity;

// The game: SDL2 hosts the surface and runs SDL_main (libmain.so) with the game folder and the data folder.
public class GameActivity extends SDLActivity {
    // Java-side failures (a library that does not load...) go to <data>/java_crash.txt: the launcher shows them
    @Override
    protected void onCreate(android.os.Bundle b) {
        final String data = dataDir();
        new java.io.File(data).mkdirs();
        final Thread.UncaughtExceptionHandler prev = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((t, e) -> {
            try (java.io.PrintWriter w = new java.io.PrintWriter(new java.io.FileWriter(data + "/java_crash.txt"))) {
                e.printStackTrace(w);
            } catch (Exception ignored) {}
            if (prev != null) prev.uncaughtException(t, e);
        });
        // The compiled pipelines kept between sessions (Turnip's own disk cache is compiled out on Android, so without
        // this every shader a frame meets first was compiled again each session: the long hitches). DXVK loads the
        // file at start and writes it back as it grows. In the app's files, not its cache: Android may empty that.
        try {
            android.system.Os.setenv("W3_FAST_DIR", getFilesDir().getAbsolutePath(), true);
            android.system.Os.setenv("DXVK_PIPELINE_CACHE_FILE", new java.io.File(getFilesDir(), "pipeline.cache").getAbsolutePath(), true);
        } catch (Exception ignored) {}
        super.onCreate(b);
        // the whole screen: no system bars, drawn under the camera cutout
        if (android.os.Build.VERSION.SDK_INT >= 28)
            getWindow().getAttributes().layoutInDisplayCutoutMode = android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        hideBars();
        highRefreshRate();
        fixSurfaceSize();
        watchRefresh();
        if (getIntent().getBooleanExtra("pad", true))
            addContentView(new GamepadView(this), new android.view.ViewGroup.LayoutParams(-1, -1));
        // the frame rate, top centre (with the launcher's HUD option): frames counted at the game's Present
        if (getIntent().getBooleanExtra("hud", false)) {
            final android.widget.TextView fps = new android.widget.TextView(this);
            fps.setTextColor(0xffffe08a);
            fps.setTextSize(14);
            fps.setTypeface(android.graphics.Typeface.create("sans-serif-condensed", android.graphics.Typeface.BOLD));
            fps.setShadowLayer(4, 0, 1, 0xff000000);
            fps.setPadding(0, 8, 0, 0);
            // in a small window of its own: a change of the text redraws that small buffer, not the full-screen
            // window over the game (whose redraws on the GPU made the compositor miss refreshes: frames shown late)
            final android.widget.PopupWindow pw = new android.widget.PopupWindow(fps, -2, -2, false);
            pw.setTouchable(false);
            pw.setClippingEnabled(false);
            getWindow().getDecorView().post(() -> {
                try { pw.showAtLocation(getWindow().getDecorView(), android.view.Gravity.TOP | android.view.Gravity.CENTER_HORIZONTAL, 0, 0); }
                catch (Throwable ignored) {}
            });
            final android.os.Handler fh = new android.os.Handler(android.os.Looper.getMainLooper());
            fh.post(new Runnable() {
                long lastFrames = -1, lastTime;
                @Override public void run() {
                    long f = 0;
                    try { f = nativeFrames(); } catch (Throwable ignored) {}
                    long t = System.nanoTime();
                    if (lastFrames >= 0 && t > lastTime) {
                        double v = (f - lastFrames) * 1e9 / (t - lastTime);
                        fps.setText(String.format(java.util.Locale.ROOT, "%.0f FPS  %.1f ms", v, v > 0 ? 1000 / v : 0));
                    }
                    lastFrames = f; lastTime = t;
                    fh.postDelayed(this, 1000);
                }
            });
        }
        // the loading screen covers the black surface until the game draws its first frames
        final LoadingView loading = new LoadingView(this);
        addContentView(loading, new android.view.ViewGroup.LayoutParams(-1, -1));
        final android.os.Handler h = new android.os.Handler(android.os.Looper.getMainLooper());
        h.postDelayed(new Runnable() {
            @Override public void run() {
                long frames = 0;
                try { frames = nativeFrames(); } catch (Throwable ignored) {}
                if (frames >= 3) {
                    loading.animate().alpha(0f).setDuration(600).withEndAction(() -> {
                        loading.stop();
                        android.view.ViewGroup p = (android.view.ViewGroup) loading.getParent();
                        if (p != null) p.removeView(loading);
                    }).start();
                    return;
                }
                h.postDelayed(this, 200);
            }
        }, 500);
    }

    // The screen's fastest mode (120 Hz on most phones; Android may keep 60 for a game it does not know): a frame rate
    // between 30 and 60 then waits less for the next refresh, and a limit of 40 lands on every third one.
    // With FRAME PACING and a limit of 30 or 60 the screen is left alone, as in RA3 Native: no mode request, no
    // content frame rate. Asked for 120 Hz and a 30 fps surface, the system (frame rate override) skipped refreshes
    // of its own, and 5-12% of frames ready in time reached the screen a refresh late.
    private boolean plainScreen() {
        int limit = getIntent().getIntExtra("fpslimit", 0);
        return getIntent().getBooleanExtra("pacing", true) && limit > 0 && 60 % limit == 0;
    }

    private void highRefreshRate() {
        if (android.os.Build.VERSION.SDK_INT < 23) return;
        android.view.Display d = getWindowManager().getDefaultDisplay();
        android.view.Display.Mode cur = d.getMode(), best = cur;
        for (android.view.Display.Mode m : d.getSupportedModes())
            if (m.getPhysicalWidth() == cur.getPhysicalWidth() && m.getPhysicalHeight() == cur.getPhysicalHeight() && m.getRefreshRate() > best.getRefreshRate())
                best = m;
        android.view.WindowManager.LayoutParams lp = getWindow().getAttributes();
        bestRefresh = best.getRefreshRate();
        if (plainScreen()) return;
        lp.preferredDisplayModeId = best.getModeId();
        lp.preferredRefreshRate = best.getRefreshRate();
        getWindow().setAttributes(lp);
    }

    // The surface's buffers at the game's own resolution: the display hardware stretches them to the screen for free.
    // (Otherwise DXVK scales every frame up to 2800x1260 on the GPU and the compositor moves three times the pixels.)
    private void fixSurfaceSize() {
        if (!getIntent().getBooleanExtra("scaler", true) || mSurface == null) return;
        String res = getIntent().getStringExtra("res");
        if (res == null || res.isEmpty()) return;
        android.util.DisplayMetrics dm = new android.util.DisplayMetrics();
        getWindowManager().getDefaultDisplay().getRealMetrics(dm);
        int sw = Math.max(dm.widthPixels, dm.heightPixels), sh = Math.min(dm.widthPixels, dm.heightPixels);
        int w = 0, h = 0;
        try {
            int x = res.indexOf('x');
            if (x > 0) { w = Integer.parseInt(res.substring(0, x).trim()); h = Integer.parseInt(res.substring(x + 1).trim()); }
            else { int p = Integer.parseInt(res.replace("%", "").trim()); if (p > 0 && p < 100) { w = sw * p / 100; h = sh * p / 100; } }
        } catch (NumberFormatException e) { return; }
        w &= ~1; h &= ~1;
        if (w <= 0 || h <= 0 || w >= sw) return;
        // SDL adds the view with WRAP_CONTENT, and a SurfaceView with a fixed size measures itself to that size: it would
        // sit in the corner, unscaled. MATCH_PARENT makes the view the whole screen and only the buffer small.
        mSurface.setLayoutParams(new android.widget.RelativeLayout.LayoutParams(-1, -1));
        mSurface.getHolder().setFixedSize(w, h);
    }

    public static native void nativeRefresh(float hz, float best);
    public static native void nativeVsync(long frameTimeNanos);
    float bestRefresh = 0;

    // the refresh rate the screen really runs at, into w3.log when it changes (checked every 2 s); with a frame
    // limit, the surface says its content rate so the system can pick a mode it divides (40 -> 120 Hz)
    private void watchRefresh() {
        final int limit = getIntent().getIntExtra("fpslimit", 0);
        if (limit > 0 && !plainScreen() && android.os.Build.VERSION.SDK_INT >= 30 && mSurface != null) {
            try {
                if (android.os.Build.VERSION.SDK_INT >= 31)
                    mSurface.getHolder().getSurface().setFrameRate(limit, android.view.Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE, android.view.Surface.CHANGE_FRAME_RATE_ALWAYS);
                else
                    mSurface.getHolder().getSurface().setFrameRate(limit, android.view.Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
            } catch (Throwable ignored) {}
        }
        if (limit > 0) {
            final android.view.Choreographer ch = android.view.Choreographer.getInstance();
            ch.postFrameCallback(new android.view.Choreographer.FrameCallback() {
                @Override public void doFrame(long t) {
                    try { nativeVsync(t); } catch (Throwable ignored) {}
                    ch.postFrameCallback(this);
                }
            });
        }
        final android.os.Handler h = new android.os.Handler(android.os.Looper.getMainLooper());
        h.postDelayed(new Runnable() {
            float last = -1;
            @Override public void run() {
                float hz = getWindowManager().getDefaultDisplay().getRefreshRate();
                if (Math.abs(hz - last) > 0.5f) {
                    try { nativeRefresh(hz, bestRefresh); last = hz; } catch (Throwable ignored) {}
                }
                h.postDelayed(this, 2000);
            }
        }, 3000);
    }

    // frames the game has shown (libmain.so)
    public static native long nativeFrames();

    private void hideBars() {
        getWindow().getDecorView().setSystemUiVisibility(android.view.View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
            | android.view.View.SYSTEM_UI_FLAG_FULLSCREEN | android.view.View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
            | android.view.View.SYSTEM_UI_FLAG_LAYOUT_STABLE | android.view.View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
            | android.view.View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) { hideBars(); highRefreshRate(); }   // (some systems apply the mode request only with focus)
    }

    // XInput user 0 (libmain.so)
    public static native void nativePad(int buttons, float lx, float ly, float rx, float ry, float lt, float rt);

    private String dataDir() {
        String game = getIntent().getStringExtra("game");
        String data = getIntent().getStringExtra("data");
        if (data == null) data = (game == null ? "/storage/emulated/0/Witcher3" : game) + "/w3native";
        return data;
    }

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL2", "main" };
    }

    @Override
    protected String[] getArguments() {
        String game = getIntent().getStringExtra("game");
        String data = getIntent().getStringExtra("data");
        if (game == null) game = "/storage/emulated/0/Witcher3";
        if (data == null) data = game + "/w3native";
        String driver = getIntent().getStringExtra("driver");
        return new String[] { game, data, getApplicationInfo().nativeLibraryDir, driver == null ? "" : driver,
            java.util.Locale.getDefault().getLanguage(), getIntent().getBooleanExtra("pad", true) ? "1" : "0",
            getIntent().getBooleanExtra("video", false) ? "1" : "0",
            str(getIntent().getStringExtra("lang")), str(getIntent().getStringExtra("speech")),
            str(getIntent().getStringExtra("res")),
            getIntent().getBooleanExtra("onecore", false) ? "1" : "0",
            getIntent().getBooleanExtra("profile", false) ? "1" : "0",
            getIntent().getBooleanExtra("hud", false) ? "1" : "0",
            getIntent().getBooleanExtra("relaxed", true) ? "1" : "0",
            String.valueOf(getIntent().getIntExtra("quality", 0)),
            String.valueOf(getIntent().getIntExtra("gpumode", 0)),
            getIntent().getBooleanExtra("gpudiag", false) ? "1" : "0",
            String.valueOf(getIntent().getIntExtra("fpslimit", 0)),
            getIntent().getBooleanExtra("bigcores", true) ? "1" : "0",
            getIntent().getBooleanExtra("pacing", true) ? "1" : "0",
            String.valueOf(getIntent().getIntExtra("texdetail", 0)),
            String.valueOf(getIntent().getIntExtra("tess", 0)),
            String.valueOf(getIntent().getIntExtra("worldscale", 100)),
            getIntent().getBooleanExtra("stagetest", false) ? "1" : "0",
            String.valueOf(getIntent().getIntExtra("renderload", 0)),
            getIntent().getBooleanExtra("lightground", true) ? "1" : "0" };
    }

    private static String str(String s) {
        return s == null ? "" : s;
    }
}

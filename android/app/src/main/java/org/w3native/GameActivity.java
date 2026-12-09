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
        super.onCreate(b);
        // the whole screen: no system bars, drawn under the camera cutout
        if (android.os.Build.VERSION.SDK_INT >= 28)
            getWindow().getAttributes().layoutInDisplayCutoutMode = android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        hideBars();
        if (getIntent().getBooleanExtra("pad", true))
            addContentView(new GamepadView(this), new android.view.ViewGroup.LayoutParams(-1, -1));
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
        if (hasFocus) hideBars();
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
            getIntent().getBooleanExtra("relaxed", true) ? "1" : "0" };
    }

    private static String str(String s) {
        return s == null ? "" : s;
    }
}

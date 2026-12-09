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
    }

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
        return new String[] { game, data, getApplicationInfo().nativeLibraryDir, driver == null ? "" : driver };
    }
}

package org.w3native;

import org.libsdl.app.SDLActivity;

// The game: SDL2 hosts the surface and runs SDL_main (libmain.so) with the game folder and the data folder.
public class GameActivity extends SDLActivity {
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
        return new String[] { game, data };
    }
}

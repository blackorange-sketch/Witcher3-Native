package org.w3native;

import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.view.Gravity;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;

// Picks the game folder (the one with bin/x64/witcher3.exe and content/) and starts the game.
public class LauncherActivity extends Activity {
    private EditText path;
    private TextView status;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        SharedPreferences prefs = getSharedPreferences("w3", MODE_PRIVATE);
        LinearLayout l = new LinearLayout(this);
        l.setOrientation(LinearLayout.VERTICAL);
        l.setGravity(Gravity.CENTER);
        l.setPadding(48, 48, 48, 48);
        TextView title = new TextView(this);
        title.setText("The Witcher 3 Native  (" + BuildConfig.VERSION_NAME + ")");
        title.setTextSize(22);
        l.addView(title);
        TextView hint = new TextView(this);
        hint.setText("Game folder (with bin/x64/witcher3.exe and content):");
        l.addView(hint);
        path = new EditText(this);
        path.setSingleLine(true);
        path.setText(prefs.getString("game", Environment.getExternalStorageDirectory().getPath() + "/Witcher3"));
        l.addView(path);
        Button start = new Button(this);
        start.setText("Start");
        start.setOnClickListener(v -> start());
        l.addView(start);
        status = new TextView(this);
        l.addView(status);
        setContentView(l);
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (Build.VERSION.SDK_INT >= 30 && !Environment.isExternalStorageManager()) {
            status.setText("Allow access to all files, then come back.");
            try {
                startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName())));
            } catch (Exception e) {
                startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            }
        }
    }

    private void start() {
        String game = path.getText().toString().trim();
        while (game.endsWith("/")) game = game.substring(0, game.length() - 1);
        if (!new File(game, "bin/x64/witcher3.exe").isFile()) {
            status.setText("bin/x64/witcher3.exe not found in " + game);
            return;
        }
        if (!new File(game, "bin/x64/PhysX3Common_x64.dll").isFile()) {
            status.setText("bin/x64/PhysX3Common_x64.dll not found in " + game);
            return;
        }
        getSharedPreferences("w3", MODE_PRIVATE).edit().putString("game", game).apply();
        Intent i = new Intent(this, GameActivity.class);
        i.putExtra("game", game);
        i.putExtra("data", game + "/w3native");
        startActivity(i);
    }
}

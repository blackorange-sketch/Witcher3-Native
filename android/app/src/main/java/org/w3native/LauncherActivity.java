package org.w3native;

import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.provider.Settings;
import android.view.Gravity;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.util.ArrayList;
import java.util.List;

// Finds the game folder (the one with bin/x64/witcher3.exe), lets the user pick another, and starts the game.
public class LauncherActivity extends Activity {
    private static final int PICK_FOLDER = 1;
    private EditText path;
    private TextView status;
    private boolean scanned;
    private TextView lastLog;
    private android.widget.CheckBox turnip;
    private android.widget.CheckBox padBox;
    private android.widget.CheckBox videoBox;
    private android.widget.CheckBox oneCoreBox;
    private android.widget.Spinner textLang, speechLang, scaleBox;
    private static final int[] SCALES = { 100, 90, 75, 66, 50 };

    // the languages installed: <game>/content/content0/<xx>.w3strings (text) and <xx>pc.w3speech (voices)
    static List<String> languages(String game, String suffix) {
        List<String> out = new ArrayList<>();
        File[] fs = new File(game, "content/content0").listFiles();
        if (fs != null) for (File f : fs) {
            String n = f.getName().toLowerCase();
            if (n.endsWith(suffix) && n.length() > suffix.length()) out.add(n.substring(0, n.length() - suffix.length()).toUpperCase());
        }
        java.util.Collections.sort(out);
        return out;
    }

    private void fillSpinner(android.widget.Spinner sp, List<String> items, String saved) {
        android.widget.ArrayAdapter<String> a = new android.widget.ArrayAdapter<>(this, android.R.layout.simple_spinner_item, items);
        a.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        sp.setAdapter(a);
        int i = items.indexOf(saved);
        sp.setSelection(i < 0 ? 0 : i);
    }

    // language and resolution choices for the game folder in the path box
    private void updateOptions() {
        SharedPreferences prefs = getSharedPreferences("w3", MODE_PRIVATE);
        String game = path.getText().toString().trim();
        List<String> t = new ArrayList<>(); t.add("Auto");
        t.addAll(languages(game, ".w3strings"));
        List<String> v = new ArrayList<>(); v.add("Auto");
        v.addAll(languages(game, "pc.w3speech"));
        fillSpinner(textLang, t, prefs.getString("lang", "Auto"));
        fillSpinner(speechLang, v, prefs.getString("speech", "Auto"));
        android.util.DisplayMetrics m = new android.util.DisplayMetrics();
        getWindowManager().getDefaultDisplay().getRealMetrics(m);
        int w = Math.max(m.widthPixels, m.heightPixels), h = Math.min(m.widthPixels, m.heightPixels);
        List<String> r = new ArrayList<>();
        for (int sc : SCALES) r.add(sc + "%  (" + (w * sc / 100 & ~1) + "x" + (h * sc / 100 & ~1) + ")");
        android.widget.ArrayAdapter<String> a = new android.widget.ArrayAdapter<>(this, android.R.layout.simple_spinner_item, r);
        a.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        scaleBox.setAdapter(a);
        int sel = 0, saved = prefs.getInt("scale", 100);
        for (int i = 0; i < SCALES.length; i++) if (SCALES[i] == saved) sel = i;
        scaleBox.setSelection(sel);
    }

    private LinearLayout labeled(String label, android.view.View v) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        TextView t = new TextView(this);
        t.setText(label);
        row.addView(t, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        row.addView(v, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 2));
        return row;
    }

    // a Turnip driver the user put into <game>/w3native/driver/: an adrenotools .zip or the .so itself
    static File findDriver(String game) {
        File d = new File(game, "w3native/driver");
        File[] fs = d.listFiles();
        if (fs == null) return null;
        File zip = null, so = null;
        for (File f : fs) {
            String n = f.getName().toLowerCase();
            if (n.endsWith(".so") && so == null) so = f;
            if (n.endsWith(".zip") && zip == null) zip = f;
        }
        return so != null ? so : zip;
    }

    // the driver must be loaded from the app's own storage (dlopen refuses /sdcard): copy (or unpack) it there
    private String installDriver(File src) throws java.io.IOException {
        File dir = new File(getFilesDir(), "driver");
        File[] old = dir.listFiles();
        if (old != null) for (File f : old) f.delete();
        dir.mkdirs();
        if (src.getName().toLowerCase().endsWith(".so")) {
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

    private static byte[] readAll(java.io.InputStream in) throws java.io.IOException {
        java.io.ByteArrayOutputStream o = new java.io.ByteArrayOutputStream();
        byte[] b = new byte[65536];
        int n;
        while ((n = in.read(b)) > 0) o.write(b, 0, n);
        in.close();
        return o.toByteArray();
    }

    private static void copy(java.io.InputStream in, File dst) throws java.io.IOException {
        try (java.io.OutputStream o = new java.io.FileOutputStream(dst)) {
            byte[] b = new byte[65536];
            int n;
            while ((n = in.read(b)) > 0) o.write(b, 0, n);
        } finally {
            in.close();
        }
    }

    private void updateDriverBox() {
        File d = findDriver(path.getText().toString().trim());
        turnip.setEnabled(d != null);
        turnip.setChecked(d != null && getSharedPreferences("w3", MODE_PRIVATE).getBoolean("turnip", true));
        turnip.setText(d != null ? "Turnip driver: " + d.getName() : "Turnip driver: put a .zip or .so into w3native/driver/ (the system driver lacks shaderInt64)");
    }

    private static String tail(File f, int maxBytes) {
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

    private void showLastLog() {
        String game = path.getText().toString().trim();
        if (game.isEmpty()) return;
        StringBuilder s = new StringBuilder();
        String j = tail(new File(game, "w3native/java_crash.txt"), 4000);
        if (j != null) s.append("Java:\n").append(j).append("\n");
        String w = tail(new File(game, "w3native/w3.log"), 6000);
        if (w != null) s.append("Last run (w3native/w3.log):\n").append(w);
        lastLog.setText(s.toString());
    }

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
        path.setText(prefs.getString("game", ""));
        l.addView(path);
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        Button browse = new Button(this);
        browse.setText("Choose folder");
        browse.setOnClickListener(v -> pickFolder());
        row.addView(browse, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        Button find = new Button(this);
        find.setText("Search");
        find.setOnClickListener(v -> scan(true));
        row.addView(find, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        Button start = new Button(this);
        start.setText("Start");
        start.setOnClickListener(v -> start());
        row.addView(start, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        l.addView(row);
        turnip = new android.widget.CheckBox(this);
        l.addView(turnip);
        padBox = new android.widget.CheckBox(this);
        padBox.setText("On-screen gamepad / Екранний геймпад");
        padBox.setChecked(getSharedPreferences("w3", MODE_PRIVATE).getBoolean("pad", true));
        l.addView(padBox);
        videoBox = new android.widget.CheckBox(this);
        videoBox.setText("Videos, menu background (experimental) / Відео, фон меню (експериментально)");
        videoBox.setChecked(getSharedPreferences("w3", MODE_PRIVATE).getBoolean("video", false));
        l.addView(videoBox);
        oneCoreBox = new android.widget.CheckBox(this);
        oneCoreBox.setText("Debug: one CPU core (slow) / Діагностика: одне ядро (повільно)");
        oneCoreBox.setChecked(getSharedPreferences("w3", MODE_PRIVATE).getBoolean("onecore", false));
        l.addView(oneCoreBox);
        textLang = new android.widget.Spinner(this);
        l.addView(labeled("Text language / Мова тексту", textLang));
        speechLang = new android.widget.Spinner(this);
        l.addView(labeled("Voices / Озвучка", speechLang));
        scaleBox = new android.widget.Spinner(this);
        l.addView(labeled("Resolution / Роздільність", scaleBox));
        status = new TextView(this);
        l.addView(status);
        // the end of the last run's log (and a Java failure, if any): what happened, without a cable
        lastLog = new TextView(this);
        lastLog.setTextSize(11);
        lastLog.setTypeface(android.graphics.Typeface.MONOSPACE);
        lastLog.setTextIsSelectable(true);
        android.widget.ScrollView sv = new android.widget.ScrollView(this);
        sv.addView(lastLog);
        l.addView(sv, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1));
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
            return;
        }
        showLastLog();
        updateDriverBox();
        updateOptions();
        // the saved folder is gone (or there is none yet): look for the game once
        if (!scanned && findChild(new File(path.getText().toString().trim()), "bin/x64/witcher3.exe") == null) scan(false);
    }

    // ---- case-insensitive lookups (folders unpacked from the installer may differ in case)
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

    // game folders under the storage roots, a few levels deep (Download/<app>/<game> and the like)
    private void search(File dir, int depth, List<File> out) {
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

    private void scan(boolean verbose) {
        scanned = true;
        status.setText("Searching for the game...");
        new Thread(() -> {
            List<File> found = new ArrayList<>();
            List<File> roots = new ArrayList<>();
            roots.add(Environment.getExternalStorageDirectory());
            File storage = new File("/storage");
            File[] vols = storage.listFiles();
            if (vols != null) for (File v : vols) if (!v.getName().equals("emulated") && !v.getName().equals("self") && v.canRead()) roots.add(v);
            for (File r : roots) search(r, 4, found);
            runOnUiThread(() -> {
                if (found.isEmpty()) {
                    status.setText("The game was not found. Choose its folder (the one with bin and content).");
                    return;
                }
                path.setText(found.get(0).getPath());
                updateDriverBox();
                StringBuilder s = new StringBuilder("Found: " + found.get(0).getPath());
                for (int i = 1; i < found.size(); i++) s.append("\nalso: ").append(found.get(i).getPath());
                status.setText(s.toString());
            });
        }).start();
    }

    private void pickFolder() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        try {
            startActivityForResult(i, PICK_FOLDER);
        } catch (Exception e) {
            status.setText("No folder picker on this device: type the path.");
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
        String p = rel.isEmpty() ? base : base + "/" + rel;
        path.setText(p);
        updateDriverBox();
        status.setText(findChild(new File(p), "bin/x64/witcher3.exe") != null ? "Game found in " + p : "bin/x64/witcher3.exe is not in " + p);
    }

    private void start() {
        String game = path.getText().toString().trim();
        while (game.endsWith("/")) game = game.substring(0, game.length() - 1);
        File dir = new File(game);
        if (findChild(dir, "bin/x64/witcher3.exe") == null) {
            status.setText("bin/x64/witcher3.exe not found in " + game);
            return;
        }
        if (findChild(dir, "bin/x64/PhysX3Common_x64.dll") == null) {
            status.setText("bin/x64/PhysX3Common_x64.dll not found in " + game);
            return;
        }
        getSharedPreferences("w3", MODE_PRIVATE).edit().putString("game", game).apply();
        new File(game, "w3native/java_crash.txt").delete();
        Intent i = new Intent(this, GameActivity.class);
        File drv = findDriver(game);
        getSharedPreferences("w3", MODE_PRIVATE).edit().putBoolean("turnip", turnip.isChecked()).apply();
        if (drv != null && turnip.isChecked()) {
            try {
                i.putExtra("driver", installDriver(drv));
            } catch (Exception e) {
                status.setText("Driver " + drv.getName() + ": " + e);
                return;
            }
        }
        getSharedPreferences("w3", MODE_PRIVATE).edit().putBoolean("pad", padBox.isChecked()).apply();
        i.putExtra("pad", padBox.isChecked());
        getSharedPreferences("w3", MODE_PRIVATE).edit().putBoolean("video", videoBox.isChecked()).apply();
        i.putExtra("video", videoBox.isChecked());
        getSharedPreferences("w3", MODE_PRIVATE).edit().putBoolean("onecore", oneCoreBox.isChecked()).apply();
        i.putExtra("onecore", oneCoreBox.isChecked());
        String tl = textLang.getSelectedItem() == null ? "Auto" : textLang.getSelectedItem().toString();
        String sl = speechLang.getSelectedItem() == null ? "Auto" : speechLang.getSelectedItem().toString();
        int sc = SCALES[Math.max(0, scaleBox.getSelectedItemPosition())];
        getSharedPreferences("w3", MODE_PRIVATE).edit().putString("lang", tl).putString("speech", sl).putInt("scale", sc).apply();
        i.putExtra("lang", tl.equals("Auto") ? "" : tl);
        i.putExtra("speech", sl.equals("Auto") ? "" : sl);
        i.putExtra("scale", sc);
        i.putExtra("game", game);
        i.putExtra("data", game + "/w3native");
        startActivity(i);
    }
}

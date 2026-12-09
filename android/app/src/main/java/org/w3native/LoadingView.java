package org.w3native;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RadialGradient;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.view.View;

// The game's loading screen until its first frames: the title over a dark mist, a slowly turning ring of runes
// (a witcher's medallion), "LOADING" with a pulse, and a hint. Swallows touches while it is up.
public class LoadingView extends View {
    final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG), t = new Paint(Paint.ANTI_ALIAS_FLAG);
    final Typeface serifBold = Typeface.create(Typeface.SERIF, Typeface.BOLD);
    final Typeface condensed = Typeface.create("sans-serif-condensed", Typeface.BOLD);
    final long t0 = System.currentTimeMillis();
    Shader bg, glow;
    boolean running = true;
    static final String[] HINTS = {
        "The first start builds the shader cache: later starts are faster",
        "Resolution in the launcher: lower is faster and cooler",
        "A real gamepad works too: connect it before the start",
    };
    final String hint = HINTS[(int) (System.currentTimeMillis() / 1000 % HINTS.length)];

    public LoadingView(Context c) { super(c); setClickable(true); }

    void stop() { running = false; }

    float dp(float v) { return v * getResources().getDisplayMetrics().density; }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) {
        bg = new LinearGradient(0, 0, 0, h, new int[]{0xff0a0d10, 0xff111519, 0xff040506}, new float[]{0f, 0.55f, 1f}, Shader.TileMode.CLAMP);
        glow = new RadialGradient(w * 0.5f, h * 0.46f, Math.max(w, h) * 0.45f, new int[]{0x403a0a0c, 0x00000000}, null, Shader.TileMode.CLAMP);
    }

    @Override
    protected void onDraw(Canvas c) {
        int w = getWidth(), h = getHeight();
        if (bg == null) return;
        long ms = System.currentTimeMillis() - t0;
        p.setShader(bg); c.drawRect(0, 0, w, h, p);
        p.setShader(glow); c.drawRect(0, 0, w, h, p);
        p.setShader(null);

        float cx = w * 0.5f, cy = h * 0.42f, r = Math.min(w, h) * 0.17f;
        // the medallion: an outer ring, rune ticks turning, an inner ring turning the other way
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(dp(2));
        p.setColor(0xff8e928f);
        c.drawCircle(cx, cy, r, p);
        p.setStrokeWidth(dp(1));
        p.setColor(0x80cfa75a);
        c.drawCircle(cx, cy, r * 0.8f, p);
        float a1 = ms * 0.02f, a2 = -ms * 0.035f;
        c.save(); c.rotate(a1, cx, cy);
        p.setStrokeWidth(dp(2));
        for (int i = 0; i < 24; i++) {
            float ang = (float) (i * Math.PI * 2 / 24);
            float len = i % 3 == 0 ? r * 0.12f : r * 0.06f;
            float x0 = cx + (float) Math.cos(ang) * (r * 0.84f), y0 = cy + (float) Math.sin(ang) * (r * 0.84f);
            float x1 = cx + (float) Math.cos(ang) * (r * 0.84f + len), y1 = cy + (float) Math.sin(ang) * (r * 0.84f + len);
            p.setColor(i % 3 == 0 ? 0xffcfa75a : 0x90cfd6da);
            c.drawLine(x0, y0, x1, y1, p);
        }
        c.restore();
        // a red arc running around the ring
        c.save(); c.rotate(a2, cx, cy);
        p.setStrokeWidth(dp(3));
        p.setColor(0xffa3191c);
        c.drawArc(cx - r * 1.08f, cy - r * 1.08f, cx + r * 1.08f, cy + r * 1.08f, 0, 70, false, p);
        p.setColor(0x60a3191c);
        c.drawArc(cx - r * 1.08f, cy - r * 1.08f, cx + r * 1.08f, cy + r * 1.08f, 180, 40, false, p);
        c.restore();
        // a wolf's head, very plainly: two ears and a muzzle
        p.setStyle(Paint.Style.FILL);
        p.setColor(0xffb9bdb8);
        Path wolf = new Path();
        float s = r * 0.45f;
        wolf.moveTo(cx - s * 0.9f, cy - s * 0.9f);
        wolf.lineTo(cx - s * 0.45f, cy - s * 0.35f);
        wolf.lineTo(cx + s * 0.45f, cy - s * 0.35f);
        wolf.lineTo(cx + s * 0.9f, cy - s * 0.9f);
        wolf.lineTo(cx + s * 0.75f, cy + s * 0.05f);
        wolf.lineTo(cx + s * 0.25f, cy + s * 0.95f);
        wolf.lineTo(cx, cy + s * 1.05f);
        wolf.lineTo(cx - s * 0.25f, cy + s * 0.95f);
        wolf.lineTo(cx - s * 0.75f, cy + s * 0.05f);
        wolf.close();
        c.drawPath(wolf, p);
        p.setColor(0xffa3191c);
        c.drawCircle(cx - s * 0.32f, cy - s * 0.02f, s * 0.09f, p);
        c.drawCircle(cx + s * 0.32f, cy - s * 0.02f, s * 0.09f, p);

        // title and loading
        t.setTextAlign(Paint.Align.CENTER);
        t.setTypeface(serifBold);
        t.setLetterSpacing(0.12f);
        t.setTextSize(Math.min(w, h) * 0.075f);
        t.setColor(0xffe6e1d6);
        c.drawText("THE WITCHER", cx, cy + r * 1.75f, t);
        t.setTypeface(condensed);
        t.setLetterSpacing(0.45f);
        t.setTextSize(Math.min(w, h) * 0.03f);
        int pulse = (int) (140 + 115 * (0.5 + 0.5 * Math.sin(ms * 0.004)));
        t.setColor((pulse << 24) | 0xcfa75a);
        int dots = (int) (ms / 400 % 4);
        c.drawText("LOADING" + "...".substring(0, dots) + "   ".substring(0, 3 - dots), cx, cy + r * 2.15f, t);
        t.setLetterSpacing(0.05f);
        t.setTextSize(Math.min(w, h) * 0.024f);
        t.setColor(0xff7d7b75);
        c.drawText(hint, cx, h - dp(22), t);
        if (running) postInvalidateDelayed(33);
    }
}

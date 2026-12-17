package org.w3native;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.view.MotionEvent;
import android.view.View;

// An Xbox-style pad drawn over the game: two sticks, A/B/X/Y, a d-pad, bumpers, triggers, View/Menu and the stick
// clicks. Every change is sent to XInput user 0 (GameActivity.nativePad). Multi-touch: each finger keeps the control
// it pressed first; a stick follows its finger from where it touched down inside the stick's zone.
public class GamepadView extends View {
    // XINPUT_GAMEPAD_* buttons
    static final int UP = 0x1, DOWN = 0x2, LEFT = 0x4, RIGHT = 0x8, START = 0x10, BACK = 0x20, L3 = 0x40, R3 = 0x80,
        LB = 0x100, RB = 0x200, A = 0x1000, B = 0x2000, X = 0x4000, Y = 0x8000, LT = 0x10000, RT = 0x20000;

    static class Btn {
        final int mask; final String label; float x, y, r; final float fx, fy, fr;
        Btn(int mask, String label, float fx, float fy, float fr) { this.mask = mask; this.label = label; this.fx = fx; this.fy = fy; this.fr = fr; }
    }
    static class Stick {
        final boolean left; float cx, cy, r, ox, oy, kx, ky; int pointer = -1; RectF zone = new RectF();
        Stick(boolean left) { this.left = left; }
    }

    // positions: fx of the width, fy and fr of the height (landscape)
    private final Btn[] btns = {
        new Btn(A, "A", 0.885f, 0.80f, 0.065f), new Btn(B, "B", 0.945f, 0.66f, 0.065f),
        new Btn(X, "X", 0.825f, 0.66f, 0.065f), new Btn(Y, "Y", 0.885f, 0.52f, 0.065f),
        new Btn(UP, "▲", 0.10f, 0.30f, 0.05f), new Btn(DOWN, "▼", 0.10f, 0.50f, 0.05f),
        new Btn(LEFT, "◀", 0.055f, 0.40f, 0.05f), new Btn(RIGHT, "▶", 0.145f, 0.40f, 0.05f),
        new Btn(LB, "LB", 0.05f, 0.11f, 0.06f), new Btn(LT, "LT", 0.15f, 0.11f, 0.06f),
        new Btn(RT, "RT", 0.85f, 0.11f, 0.06f), new Btn(RB, "RB", 0.95f, 0.11f, 0.06f),
        new Btn(BACK, "⧉", 0.43f, 0.08f, 0.045f), new Btn(START, "≡", 0.57f, 0.08f, 0.045f),
        new Btn(L3, "L3", 0.29f, 0.92f, 0.045f), new Btn(R3, "R3", 0.60f, 0.92f, 0.045f),
    };
    private final Stick ls = new Stick(true), rs = new Stick(false);
    private final java.util.HashMap<Integer, Btn> held = new java.util.HashMap<>();
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), line = new Paint(Paint.ANTI_ALIAS_FLAG), text = new Paint(Paint.ANTI_ALIAS_FLAG);
    private int buttons, sent = -1;
    private float slx, sly, srx, sry, sentAxes = Float.NaN;

    public GamepadView(Context c) {
        super(c);
        line.setStyle(Paint.Style.STROKE);
        line.setColor(0x90ffffff);
        text.setColor(0xc0ffffff);
        text.setTextAlign(Paint.Align.CENTER);
    }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) {
        for (Btn b : btns) { b.x = b.fx * w; b.y = b.fy * h; b.r = b.fr * h; }
        float sr = 0.15f * h;
        ls.r = rs.r = sr;
        ls.cx = ls.kx = 0.17f * w; ls.cy = ls.ky = 0.76f * h;
        rs.cx = rs.kx = 0.70f * w; rs.cy = rs.ky = 0.74f * h;
        ls.ox = ls.cx; ls.oy = ls.cy; rs.ox = rs.cx; rs.oy = rs.cy;
        ls.zone.set(0, 0.55f * h, 0.42f * w, h);            // lower left
        rs.zone.set(0.45f * w, 0.45f * h, 0.78f * w, h);   // lower middle-right, left of A/B/X/Y
        line.setStrokeWidth(0.004f * h);
        text.setTextSize(0.045f * h);
    }

    @Override
    protected void onDraw(Canvas cv) {
        for (Btn b : btns) {
            boolean on = (buttons & b.mask) != 0;
            fill.setColor(on ? 0x80ffffff : 0x30000000);
            cv.drawCircle(b.x, b.y, b.r, fill);
            cv.drawCircle(b.x, b.y, b.r, line);
            cv.drawText(b.label, b.x, b.y + text.getTextSize() * 0.35f, text);
        }
        for (Stick s : new Stick[] { ls, rs }) {
            fill.setColor(0x25000000);
            cv.drawCircle(s.ox, s.oy, s.r, fill);
            cv.drawCircle(s.ox, s.oy, s.r, line);
            fill.setColor(s.pointer >= 0 ? 0x80ffffff : 0x50ffffff);
            cv.drawCircle(s.kx, s.ky, s.r * 0.42f, fill);
        }
    }

    private Btn hit(float x, float y) {
        Btn best = null;
        float bd = Float.MAX_VALUE;
        for (Btn b : btns) {
            float d = (x - b.x) * (x - b.x) + (y - b.y) * (y - b.y);
            float rr = b.r * 1.35f;   // a little forgiving
            if (d < rr * rr && d < bd) { bd = d; best = b; }
        }
        return best;
    }

    private void moveStick(Stick s, float x, float y) {
        float dx = x - s.ox, dy = y - s.oy, d = (float) Math.hypot(dx, dy);
        if (d > s.r) { dx *= s.r / d; dy *= s.r / d; }
        s.kx = s.ox + dx; s.ky = s.oy + dy;
        float vx = dx / s.r, vy = -dy / s.r;   // XInput: up is positive
        if (s.left) { slx = vx; sly = vy; } else { srx = vx; sry = vy; }
    }

    private void releaseStick(Stick s) {
        s.pointer = -1;
        s.ox = s.kx = s.cx; s.oy = s.ky = s.cy;
        if (s.left) { slx = 0; sly = 0; } else { srx = 0; sry = 0; }
    }

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        int a = e.getActionMasked(), idx = e.getActionIndex();
        switch (a) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                int id = e.getPointerId(idx);
                float x = e.getX(idx), y = e.getY(idx);
                Btn b = hit(x, y);
                if (b != null) held.put(id, b);
                else if (ls.pointer < 0 && ls.zone.contains(x, y)) { ls.pointer = id; ls.ox = x; ls.oy = y; moveStick(ls, x, y); }
                else if (rs.pointer < 0 && rs.zone.contains(x, y)) { rs.pointer = id; rs.ox = x; rs.oy = y; moveStick(rs, x, y); }
                break;
            }
            case MotionEvent.ACTION_MOVE:
                for (int i = 0; i < e.getPointerCount(); i++) {
                    int id = e.getPointerId(i);
                    if (id == ls.pointer) moveStick(ls, e.getX(i), e.getY(i));
                    else if (id == rs.pointer) moveStick(rs, e.getX(i), e.getY(i));
                    else if (held.containsKey(id)) {
                        // sliding between d-pad arrows / face buttons
                        Btn b = hit(e.getX(i), e.getY(i));
                        if (b != null) held.put(id, b);
                    }
                }
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_CANCEL: {
                if (a == MotionEvent.ACTION_CANCEL) { held.clear(); releaseStick(ls); releaseStick(rs); break; }
                int id = e.getPointerId(idx);
                held.remove(id);
                if (id == ls.pointer) releaseStick(ls);
                if (id == rs.pointer) releaseStick(rs);
                if (a == MotionEvent.ACTION_UP) { held.clear(); if (ls.pointer >= 0) releaseStick(ls); if (rs.pointer >= 0) releaseStick(rs); }
                break;
            }
        }
        buttons = 0;
        for (Btn b : held.values()) buttons |= b.mask;
        send();
        requestRedraw();
        return true;
    }

    // The overlay is a full-screen window over the game: each redraw is GPU work and a new full-screen buffer for the
    // compositor, which then missed refreshes (frames shown late). Redrawn only for a change you can see: a button at
    // once (at most every 33 ms), the sticks' knobs at most every 100 ms and only when they moved.
    private int drawnButtons = -1;
    private float drawnKnobs = Float.NaN;
    private long lastKnobDraw;
    private boolean redrawPending;

    private float knobs() { return ls.kx + ls.ky * 3 + rs.kx * 7 + rs.ky * 13 + (ls.pointer >= 0 ? 1e6f : 0) + (rs.pointer >= 0 ? 2e6f : 0); }

    private void requestRedraw() {
        if (redrawPending) return;
        boolean buttonsChanged = buttons != drawnButtons;
        float k = knobs();
        boolean knobsMoved = Float.isNaN(drawnKnobs) || Math.abs(k - drawnKnobs) > 0.02f * getHeight();
        if (!buttonsChanged && !knobsMoved) return;
        long now = android.os.SystemClock.uptimeMillis();
        long wait = buttonsChanged ? 0 : Math.max(0, 100 - (now - lastKnobDraw));
        redrawPending = true;
        postDelayed(() -> {
            redrawPending = false;
            drawnButtons = buttons;
            drawnKnobs = knobs();
            lastKnobDraw = android.os.SystemClock.uptimeMillis();
            invalidate();
        }, wait);
    }

    private void send() {
        float axes = slx * 1.1f + sly * 3.3f + srx * 7.7f + sry * 13.13f;
        if (buttons == sent && axes == sentAxes) return;
        sent = buttons; sentAxes = axes;
        try {
            GameActivity.nativePad(buttons & 0xffff, slx, sly, srx, sry, (buttons & LT) != 0 ? 1f : 0f, (buttons & RT) != 0 ? 1f : 0f);
        } catch (UnsatisfiedLinkError ignored) {}
    }
}

package com.ashu.tiltarcade;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.GestureDescription;
import android.annotation.SuppressLint;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothGatt;
import android.bluetooth.BluetoothGattCallback;
import android.bluetooth.BluetoothGattCharacteristic;
import android.bluetooth.BluetoothGattDescriptor;
import android.bluetooth.BluetoothGattService;
import android.bluetooth.BluetoothManager;
import android.bluetooth.BluetoothProfile;
import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.util.DisplayMetrics;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowManager;
import android.view.accessibility.AccessibilityEvent;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;

import java.util.ArrayList;
import java.util.List;
import java.util.UUID;

/**
 * Glove Touch: Tilt Glove se KISI BHI game pe touch.
 * Glove ka live data (Bluetooth, Glove Studio wali service) padhta hai aur screen pe tap / hold / swipe / joystick karta hai.
 * Har game (app) ka apna layout save hota hai.
 */
public class GloveTouchService extends AccessibilityService {
    static GloveTouchService inst;
    static final UUID SVC = UUID.fromString("7a1c0000-5a3e-4b8e-9c2d-4f1a7d9e2b00");
    static final UUID LIVE = UUID.fromString("7a1c0002-5a3e-4b8e-9c2d-4f1a7d9e2b00");
    static final UUID CMD = UUID.fromString("7a1c0003-5a3e-4b8e-9c2d-4f1a7d9e2b00");
    static final UUID CCCD = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb");

    // trigger: glove ki kaunsi harkat
    static final String[] TRIG = {"Haath LEFT jhukao", "Haath RIGHT jhukao", "Haath UPAR (peeche)", "Haath NEECHE (aage)", "Pehli ungli", "Beech ungli", "Teesri ungli", "Swing / jhatka", "JOYSTICK (haath se)"};
    static final String[] TSHORT = {"←", "→", "↑", "↓", "P", "B", "T", "⚡", "🕹"};
    // action: screen pe kya ho
    static final String[] ACT = {"Tap", "Hold (pakde raho)", "Swipe upar", "Swipe neeche", "Swipe left", "Swipe right", "Double tap"};
    static final String[] ASHORT = {"tap", "hold", "↑sw", "↓sw", "←sw", "→sw", "2tap"};

    static class Mark { float fx, fy; int trig, act; boolean on; GestureDescription.StrokeDescription stroke; float lx, ly; boolean ending; }

    final Handler h = new Handler(Looper.getMainLooper());
    WindowManager wm;
    BluetoothGatt gatt;
    BluetoothGattCharacteristic cmdChr;
    volatile boolean connected = false;
    boolean enabled = true, editing = false, gestureBusy = false;
    String pkg = "default";
    final List<Mark> marks = new ArrayList<>();
    final List<float[]> pendingTaps = new ArrayList<>();      // {x, y, type(0 tap,1 swipe), dx, dy}
    // glove state
    float[] q = {1, 0, 0, 0}, q0 = null;
    int fingers = 0; float rate = 0; float roll = 0, pitch = 0;
    View fab, menu, editRoot;
    TextView fabTxt;
    int seq = 1;
    volatile int gloveMode = -1; int prevMode = 0;
    int sw, sh;

    @Override public void onServiceConnected() {
        inst = this;
        wm = (WindowManager) getSystemService(Context.WINDOW_SERVICE);
        readScreen();
        showFab();
        connectGlove();
        Toast.makeText(this, "Glove Touch chalu — glove se jod rahe hain", Toast.LENGTH_SHORT).show();
    }

    @Override public void onAccessibilityEvent(AccessibilityEvent e) {
        if (e.getEventType() != AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED || e.getPackageName() == null) return;
        String p = e.getPackageName().toString();
        // Tilt Arcade khud (Chrome mein chalta hai) = glove apne GAME mode mein hi rahe, Glove Touch beech mein na aaye
        if (p.equals(getPackageName()) || p.equals("com.android.chrome") || p.startsWith("com.android.systemui") || p.contains("inputmethod") || p.contains("keyboard") || editing) { if (!editing && !p.equals(pkg) && (p.equals("com.android.chrome") || p.equals(getPackageName()))) { releaseAll(); pkg = p; marks.clear(); updateFab(); syncMode(); } return; }
        if (!p.equals(pkg)) { releaseAll(); pkg = p; loadLayout(); updateFab(); syncMode(); }
    }

    @Override public void onInterrupt() {}

    @Override public void onDestroy() {
        inst = null;
        if (gloveMode == 2) sendCmd(prevMode == 1 ? 7 : prevMode == 3 ? 10 : 6);   // glove ko pehle wale mode mein wapas
        h.postDelayed(() -> { try { if (gatt != null) gatt.close(); } catch (Exception ignored) {} }, 300);
        removeView(fab); removeView(menu); removeView(editRoot);
        super.onDestroy();
    }

    void readScreen() { DisplayMetrics m = new DisplayMetrics(); wm.getDefaultDisplay().getRealMetrics(m); sw = m.widthPixels; sh = m.heightPixels; }
    int dp(float v) { return (int) (v * getResources().getDisplayMetrics().density + 0.5f); }

    // ================= Bluetooth: glove ka live data =================
    @SuppressLint("MissingPermission")
    void connectGlove() {
        try {
            BluetoothManager bm = (BluetoothManager) getSystemService(Context.BLUETOOTH_SERVICE);
            BluetoothAdapter ad = bm.getAdapter();
            if (ad == null || !ad.isEnabled()) { retryLater(); return; }
            BluetoothDevice dev = null;
            for (BluetoothDevice d : ad.getBondedDevices()) { String n = d.getName(); if (n != null && n.toLowerCase().contains("tilt glove")) dev = d; }
            if (dev == null) { toast("Pehle Bluetooth mein 'Tilt Glove 2' pair karo"); retryLater(); return; }
            gatt = dev.connectGatt(this, false, cb, BluetoothDevice.TRANSPORT_LE);
        } catch (SecurityException se) { toast("Glove Touch app kholo aur Bluetooth permission do"); }
        catch (Exception ex) { retryLater(); }
    }
    final Runnable keepAlive = new Runnable() { @Override public void run() { if (inst == null || !connected) return; sendCmd(12); h.postDelayed(this, 10000); } };   // glove: live data bhejte raho
    void retryLater() { h.postDelayed(() -> { if (inst != null && !connected) connectGlove(); }, 4000); }

    final BluetoothGattCallback cb = new BluetoothGattCallback() {
        @SuppressLint("MissingPermission")
        @Override public void onConnectionStateChange(BluetoothGatt g, int status, int st) {
            if (st == BluetoothProfile.STATE_CONNECTED) { try { g.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH); g.discoverServices(); } catch (SecurityException ignored) {} }
            else if (st == BluetoothProfile.STATE_DISCONNECTED) {
                connected = false; h.post(() -> { releaseAll(); updateFab(); });
                try { g.close(); } catch (SecurityException ignored) {}
                gatt = null; retryLater();
            }
        }
        @SuppressLint("MissingPermission")
        @Override public void onServicesDiscovered(BluetoothGatt g, int status) {
            BluetoothGattService s = g.getService(SVC);
            if (s == null) { h.post(() -> toast("Glove mein purana code hai — naya TiltGlove.ino upload karo")); return; }
            BluetoothGattCharacteristic live = s.getCharacteristic(LIVE);
            cmdChr = s.getCharacteristic(CMD);
            try {
                g.setCharacteristicNotification(live, true);
                BluetoothGattDescriptor d = live.getDescriptor(CCCD);
                if (d != null) { d.setValue(BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE); g.writeDescriptor(d); }
            } catch (SecurityException ignored) {}
            connected = true;
            h.post(() -> updateFab());
        }
        @Override public void onDescriptorWrite(BluetoothGatt g, BluetoothGattDescriptor d, int status) { h.postDelayed(GloveTouchService.this::syncMode, 300); h.postDelayed(keepAlive, 700); }
        @Override public void onCharacteristicChanged(BluetoothGatt g, BluetoothGattCharacteristic c) { onLive(c.getValue()); }
        @Override public void onCharacteristicChanged(BluetoothGatt g, BluetoothGattCharacteristic c, byte[] v) { onLive(v); }
    };

    @SuppressLint("MissingPermission")
    void sendCmd(int c) {
        if (gatt == null || cmdChr == null) return;
        seq = (seq % 250) + 1;
        try { cmdChr.setValue(new byte[]{(byte) c, (byte) seq}); cmdChr.setWriteType(BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT); gatt.writeCharacteristic(cmdChr); }
        catch (Exception ignored) {}
    }

    void onLive(byte[] v) {
        if (v == null || v.length < 12) return;
        final int f = v[1] & 0xFF; final float r = (v[3] & 0xFF) * 4f; gloveMode = v[0] & 0xFF;
        final float[] nq = new float[4];
        for (int k = 0; k < 4; k++) nq[k] = (short) ((v[4 + 2 * k] & 0xFF) | (v[5 + 2 * k] << 8)) / 16384f;
        h.post(() -> { fingers = f; rate = r; q = nq; if (q0 == null) q0 = nq.clone(); process(); });
    }

    // ================= haath ka jhukav (neutral se) =================
    static float[] qmul(float[] a, float[] b) { return new float[]{a[0]*b[0]-a[1]*b[1]-a[2]*b[2]-a[3]*b[3], a[0]*b[1]+a[1]*b[0]+a[2]*b[3]-a[3]*b[2], a[0]*b[2]-a[1]*b[3]+a[2]*b[0]+a[3]*b[1], a[0]*b[3]+a[1]*b[2]-a[2]*b[1]+a[3]*b[0]}; }
    static float[] rot(float[] q, float x, float y, float z) {
        float tx = 2 * (q[2] * z - q[3] * y), ty = 2 * (q[3] * x - q[1] * z), tz = 2 * (q[1] * y - q[2] * x);
        return new float[]{x + q[0] * tx + (q[2] * tz - q[3] * ty), y + q[0] * ty + (q[3] * tx - q[1] * tz), z + q[0] * tz + (q[1] * ty - q[2] * tx)};
    }
    void center() { q0 = q.clone(); toast("Haath center ✓"); }

    /** Glove ko TOUCH mode tabhi, jab is game ka layout bana ho aur control ON ho. Warna glove apne mode mein (game / mouse / controller). */
    void syncMode() {
        if (!connected || gloveMode < 0) return;
        boolean want = enabled && !editing && !marks.isEmpty();
        if (want && gloveMode != 2) { prevMode = gloveMode; sendCmd(9); }
        else if (!want && gloveMode == 2) sendCmd(prevMode == 1 ? 7 : prevMode == 3 ? 10 : 6);
    }

    boolean trig(int t) {
        float th = 0.30f;                                      // ~17 degree
        switch (t) {
            case 0: return roll < -th;
            case 1: return roll > th;
            case 2: return pitch > th;
            case 3: return pitch < -th;
            case 4: return (fingers & 1) != 0;
            case 5: return (fingers & 2) != 0;
            case 6: return (fingers & 4) != 0;
            case 7: return rate > 300;
            default: return false;
        }
    }

    long lastSwing = 0;
    void process() {
        if (q0 == null) return;
        // neutral ke hisaab se: haath ke apne frame mein ghumaav (X = side, Y = ungliyan, Z = haath ki peeth)
        float[] c0 = {q0[0], -q0[1], -q0[2], -q0[3]};
        float[] d = qmul(c0, q);
        float[] fw = rot(d, 0, 1, 0), sd = rot(d, 1, 0, 0);
        pitch = (float) Math.asin(Math.max(-1, Math.min(1, fw[2])));
        roll = (float) -Math.asin(Math.max(-1, Math.min(1, sd[2])));
        if (fab != null && fabTxt != null && editing) fabTxt.setText(String.format("%.0f° %.0f°", Math.toDegrees(roll), Math.toDegrees(pitch)));
        if (!enabled || editing || !connected) return;
        long now = System.currentTimeMillis();
        boolean swingNow = rate > 300 && now - lastSwing > 350;
        for (Mark m : marks) {
            boolean a = m.trig == 7 ? swingNow : (m.trig == 8 ? true : trig(m.trig));
            if (m.trig == 8) { if (!m.on) { m.on = true; } continue; }                  // joystick hamesha chalu
            if (a && !m.on) {
                m.on = true;
                float x = m.fx * sw, y = m.fy * sh, L = Math.min(sw, sh) * 0.18f;
                switch (m.act) {
                    case 0: pendingTaps.add(new float[]{x, y, 0, 0, 0}); break;
                    case 2: pendingTaps.add(new float[]{x, y, 1, 0, -L}); break;
                    case 3: pendingTaps.add(new float[]{x, y, 1, 0, L}); break;
                    case 4: pendingTaps.add(new float[]{x, y, 1, -L, 0}); break;
                    case 5: pendingTaps.add(new float[]{x, y, 1, L, 0}); break;
                    case 6: pendingTaps.add(new float[]{x, y, 0, 0, 0}); pendingTaps.add(new float[]{x, y, 2, 0, 0}); break;
                }
            } else if (!a && m.on) { m.on = false; if (m.act == 1 && m.stroke != null) m.ending = true; }
        }
        if (swingNow) lastSwing = now;
        pump();
    }

    // ================= screen pe touch (gesture engine) =================
    boolean active() { return enabled && !editing && connected; }
    boolean needsContinue() {
        for (Mark m : marks) { if (m.ending) return true; if (active() && ((m.act == 1 && m.on) || m.trig == 8)) return true; }
        return false;
    }

    void pump() {
        if (gestureBusy) return;
        if (Build.VERSION.SDK_INT < 26) return;
        GestureDescription.Builder b = new GestureDescription.Builder();
        int n = 0, max = GestureDescription.getMaxStrokeCount();
        final long SEG = 40;
        for (Mark m : marks) {
            boolean joy = m.trig == 8, hold = m.act == 1 && !joy;
            if (!(joy || hold) || n >= max) continue;
            if (hold && !m.on && !m.ending) continue;
            if (joy && !active() && !m.ending) continue;
            if (m.ending && m.stroke == null) { m.ending = false; continue; }
            float cx = m.fx * sw, cy = m.fy * sh, x = cx, y = cy;
            if (joy) { float R = Math.min(sw, sh) * 0.09f; x = cx + clamp(roll / 0.5f) * R; y = cy - clamp(pitch / 0.5f) * R; }
            boolean cont = !m.ending;
            Path p = new Path();
            if (m.stroke == null) { p.moveTo(x, y); m.stroke = new GestureDescription.StrokeDescription(p, 0, SEG, cont); }
            else { p.moveTo(m.lx, m.ly); p.lineTo(x == m.lx && y == m.ly ? x + 0.5f : x, y); m.stroke = m.stroke.continueStroke(p, 0, SEG, cont); }
            m.lx = x; m.ly = y;
            b.addStroke(m.stroke); n++;
            if (!cont) { m.stroke = null; m.ending = false; }
        }
        while (!pendingTaps.isEmpty() && n < max) {
            float[] t = pendingTaps.remove(0);
            Path p = new Path(); p.moveTo(t[0], t[1]);
            if (t[2] == 1) { p.lineTo(t[0] + t[3], t[1] + t[4]); b.addStroke(new GestureDescription.StrokeDescription(p, 0, 120)); }
            else if (t[2] == 2) b.addStroke(new GestureDescription.StrokeDescription(p, 110, 40));      // double tap ka doosra
            else b.addStroke(new GestureDescription.StrokeDescription(p, 0, 40));
            n++;
        }
        if (n == 0) return;
        gestureBusy = true;
        boolean ok = dispatchGesture(b.build(), new GestureResultCallback() {
            @Override public void onCompleted(GestureDescription g) { gestureBusy = false; if (needsContinue() || !pendingTaps.isEmpty()) h.post(GloveTouchService.this::pump); }
            @Override public void onCancelled(GestureDescription g) { gestureBusy = false; for (Mark m : marks) { m.stroke = null; m.ending = false; } if (needsContinue()) h.postDelayed(GloveTouchService.this::pump, 30); }
        }, null);
        if (!ok) { gestureBusy = false; for (Mark m : marks) { m.stroke = null; m.ending = false; } }
    }
    static float clamp(float v) { return Math.max(-1, Math.min(1, v)); }
    void releaseAll() {                                        // jo touch dabe hue hain unhe theek se chhodo
        pendingTaps.clear();
        for (Mark m : marks) { m.on = false; m.ending = m.stroke != null; }
        h.post(this::pump);
    }

    // ================= layout save (har game ka alag) =================
    SharedPreferences sp() { return getSharedPreferences("glovetouch", MODE_PRIVATE); }
    void loadLayout() {
        marks.clear();
        try {
            JSONArray a = new JSONArray(sp().getString("L_" + pkg, "[]"));
            for (int i = 0; i < a.length(); i++) { JSONObject o = a.getJSONObject(i); Mark m = new Mark(); m.fx = (float) o.getDouble("x"); m.fy = (float) o.getDouble("y"); m.trig = o.getInt("t"); m.act = o.getInt("a"); marks.add(m); }
        } catch (Exception ignored) {}
    }
    void saveLayout() {
        JSONArray a = new JSONArray();
        try { for (Mark m : marks) { JSONObject o = new JSONObject(); o.put("x", m.fx); o.put("y", m.fy); o.put("t", m.trig); o.put("a", m.act); a.put(o); } } catch (Exception ignored) {}
        sp().edit().putString("L_" + pkg, a.toString()).apply();
    }

    // ================= floating button + menu =================
    WindowManager.LayoutParams lp(int w, int hgt, boolean focusable) {
        WindowManager.LayoutParams p = new WindowManager.LayoutParams(w, hgt, WindowManager.LayoutParams.TYPE_ACCESSIBILITY_OVERLAY,
                (focusable ? 0 : WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE) | WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN, PixelFormat.TRANSLUCENT);
        p.gravity = Gravity.TOP | Gravity.START;
        return p;
    }
    GradientDrawable round(int color, float r) { GradientDrawable g = new GradientDrawable(); g.setColor(color); g.setCornerRadius(r); return g; }
    void removeView(View v) { try { if (v != null) wm.removeView(v); } catch (Exception ignored) {} }
    void toast(String s) { h.post(() -> Toast.makeText(this, s, Toast.LENGTH_SHORT).show()); }

    @SuppressLint("ClickableViewAccessibility")
    void showFab() {
        fabTxt = new TextView(this);
        fabTxt.setTextColor(Color.WHITE); fabTxt.setTextSize(12); fabTxt.setGravity(Gravity.CENTER); fabTxt.setTypeface(null, android.graphics.Typeface.BOLD);
        fabTxt.setBackground(round(0xE0E63957, dp(28)));
        fab = fabTxt;
        final WindowManager.LayoutParams p = lp(dp(56), dp(56), false);
        p.x = sw - dp(64); p.y = sh / 3;
        fab.setOnTouchListener(new View.OnTouchListener() {
            float sx, sy; int ox, oy; boolean moved;
            @Override public boolean onTouch(View v, MotionEvent e) {
                switch (e.getAction()) {
                    case MotionEvent.ACTION_DOWN: sx = e.getRawX(); sy = e.getRawY(); ox = p.x; oy = p.y; moved = false; return true;
                    case MotionEvent.ACTION_MOVE: if (Math.abs(e.getRawX() - sx) + Math.abs(e.getRawY() - sy) > dp(8)) moved = true;
                        p.x = ox + (int) (e.getRawX() - sx); p.y = oy + (int) (e.getRawY() - sy); try { wm.updateViewLayout(fab, p); } catch (Exception ignored) {} return true;
                    case MotionEvent.ACTION_UP: if (!moved) toggleMenu(p.x, p.y); return true;
                }
                return false;
            }
        });
        wm.addView(fab, p);
        updateFab();
    }
    void updateFab() {
        if (fabTxt == null) return;
        fabTxt.setText(!connected ? "Glove\n…" : enabled ? "Glove\nON" : "Glove\nOFF");
        fabTxt.setBackground(round(!connected ? 0xE0666677 : enabled ? 0xE0E63957 : 0xE0333344, dp(28)));
    }

    Button btn(String t, View.OnClickListener l) {
        Button b = new Button(this); b.setText(t); b.setAllCaps(false); b.setTextColor(Color.WHITE); b.setTextSize(14);
        b.setBackground(round(0xFF3A2C66, dp(12))); b.setOnClickListener(l);
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(44)); p.setMargins(0, dp(4), 0, 0); b.setLayoutParams(p);
        return b;
    }
    void toggleMenu(int x, int y) {
        if (menu != null) { removeView(menu); menu = null; return; }
        LinearLayout l = new LinearLayout(this); l.setOrientation(LinearLayout.VERTICAL); l.setPadding(dp(10), dp(10), dp(10), dp(10)); l.setBackground(round(0xF0140B24, dp(16)));
        TextView t = new TextView(this); t.setTextColor(Color.WHITE); t.setTextSize(13);
        t.setText((connected ? "Glove juda ✓" : "Glove jod rahe hain…") + "\nApp: " + pkg + "\nButtons: " + marks.size());
        l.addView(t);
        l.addView(btn(enabled ? "Glove control: ON (band karo)" : "Glove control: OFF (chalu karo)", v -> { enabled = !enabled; releaseAll(); updateFab(); syncMode(); toggleMenu(0, 0); }));
        l.addView(btn("Is game ke buttons set karo", v -> { toggleMenu(0, 0); openEditor(); }));
        l.addView(btn("Haath center karo", v -> { center(); toggleMenu(0, 0); }));
        l.addView(btn("Glove dobara jodo", v -> { try { if (gatt != null) gatt.disconnect(); } catch (Exception ignored) {} connected = false; updateFab(); h.postDelayed(this::connectGlove, 800); toggleMenu(0, 0); }));
        l.addView(btn("Band karo ✕", v -> toggleMenu(0, 0)));
        menu = l;
        WindowManager.LayoutParams p = lp(dp(270), WindowManager.LayoutParams.WRAP_CONTENT, false);
        p.x = Math.max(0, Math.min(sw - dp(280), x - dp(220))); p.y = Math.max(0, Math.min(sh - dp(330), y));
        wm.addView(menu, p);
    }

    // ================= layout editor: game ke upar gol buttons rakho =================
    FrameLayout edFrame; LinearLayout edPanel; Mark sel; TextView selTxt;
    @SuppressLint("ClickableViewAccessibility")
    void openEditor() {
        editing = true; releaseAll(); readScreen();
        FrameLayout root = new FrameLayout(this); root.setBackgroundColor(0x55000000);
        edFrame = root;
        LinearLayout top = new LinearLayout(this); top.setOrientation(LinearLayout.HORIZONTAL); top.setPadding(dp(8), dp(8), dp(8), dp(8)); top.setBackground(round(0xF0140B24, dp(14)));
        TextView info = new TextView(this); info.setTextColor(Color.WHITE); info.setTextSize(12);
        info.setText("Gol button ko game ke button ke upar kheencho.\nTap = uska kaam badlo.");
        top.addView(info, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        Button add = btn("+ Button", v -> { Mark m = new Mark(); m.fx = 0.5f; m.fy = 0.5f; m.trig = 4; m.act = 0; marks.add(m); addMarkView(m); select(m); });
        Button done = btn("Save ✓", v -> closeEditor());
        top.addView(add, new LinearLayout.LayoutParams(dp(110), dp(44)));
        top.addView(done, new LinearLayout.LayoutParams(dp(100), dp(44)));
        FrameLayout.LayoutParams tp = new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP); tp.setMargins(dp(10), dp(10), dp(10), 0);
        root.addView(top, tp);
        edPanel = new LinearLayout(this); edPanel.setOrientation(LinearLayout.VERTICAL); edPanel.setPadding(dp(10), dp(8), dp(10), dp(8)); edPanel.setBackground(round(0xF0140B24, dp(14)));
        selTxt = new TextView(this); selTxt.setTextColor(Color.WHITE); selTxt.setTextSize(13); edPanel.addView(selTxt);
        LinearLayout row = new LinearLayout(this); row.setOrientation(LinearLayout.HORIZONTAL);
        row.addView(btn("Glove: badlo", v -> { if (sel != null) { sel.trig = (sel.trig + 1) % TRIG.length; refreshSel(); } }), new LinearLayout.LayoutParams(0, dp(44), 1));
        row.addView(btn("Kaam: badlo", v -> { if (sel != null) { sel.act = (sel.act + 1) % ACT.length; refreshSel(); } }), new LinearLayout.LayoutParams(0, dp(44), 1));
        row.addView(btn("Hatao", v -> { if (sel != null) { marks.remove(sel); edFrame.removeView((View) selView()); sel = null; refreshSel(); } }), new LinearLayout.LayoutParams(dp(90), dp(44)));
        edPanel.addView(row);
        FrameLayout.LayoutParams bp = new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM); bp.setMargins(dp(10), 0, dp(10), dp(10));
        root.addView(edPanel, bp);
        for (Mark m : marks) addMarkView(m);
        refreshSel();
        editRoot = root;
        WindowManager.LayoutParams p = lp(WindowManager.LayoutParams.MATCH_PARENT, WindowManager.LayoutParams.MATCH_PARENT, false);
        wm.addView(root, p);
        if (fab != null) { removeView(fab); try { wm.addView(fab, (WindowManager.LayoutParams) fab.getLayoutParams()); } catch (Exception ignored) {} }
    }
    Object selView() { for (int i = 0; i < edFrame.getChildCount(); i++) { View v = edFrame.getChildAt(i); if (v.getTag() == sel) return v; } return null; }
    String label(Mark m) { return m.trig == 8 ? "🕹" : TSHORT[m.trig] + "\n" + ASHORT[m.act]; }
    @SuppressLint("ClickableViewAccessibility")
    void addMarkView(final Mark m) {
        final TextView v = new TextView(this); v.setTag(m); v.setText(label(m)); v.setTextColor(Color.WHITE); v.setGravity(Gravity.CENTER); v.setTextSize(12); v.setTypeface(null, android.graphics.Typeface.BOLD);
        final int S = dp(m.trig == 8 ? 96 : 64);
        GradientDrawable g = round(0xAA3DDCFF, S / 2f); g.setStroke(dp(2), Color.WHITE); v.setBackground(g);
        final FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(S, S);
        p.leftMargin = (int) (m.fx * sw) - S / 2; p.topMargin = (int) (m.fy * sh) - S / 2;
        v.setOnTouchListener(new View.OnTouchListener() {
            float sx, sy; int ox, oy; boolean moved;
            @Override public boolean onTouch(View vv, MotionEvent e) {
                switch (e.getAction()) {
                    case MotionEvent.ACTION_DOWN: sx = e.getRawX(); sy = e.getRawY(); ox = p.leftMargin; oy = p.topMargin; moved = false; select(m); return true;
                    case MotionEvent.ACTION_MOVE: if (Math.abs(e.getRawX() - sx) + Math.abs(e.getRawY() - sy) > dp(6)) moved = true;
                        p.leftMargin = ox + (int) (e.getRawX() - sx); p.topMargin = oy + (int) (e.getRawY() - sy); vv.setLayoutParams(p);
                        m.fx = (p.leftMargin + S / 2f) / sw; m.fy = (p.topMargin + S / 2f) / sh; return true;
                    case MotionEvent.ACTION_UP: return true;
                }
                return false;
            }
        });
        edFrame.addView(v, 1, p);
    }
    void select(Mark m) { sel = m; refreshSel(); }
    void refreshSel() {
        if (selTxt == null) return;
        if (sel == null) { selTxt.setText(marks.isEmpty() ? "'+ Button' dabao, phir use game ke button ke upar rakho" : "Kisi gol button ko chuno"); return; }
        selTxt.setText("Glove: " + TRIG[sel.trig] + (sel.trig == 8 ? "\n(game ke joystick ke beech mein rakho — haath jhukao to joystick chalega)" : "\nKaam: " + ACT[sel.act]));
        Object v = selView(); if (v instanceof TextView) ((TextView) v).setText(label(sel));
    }
    void closeEditor() {
        saveLayout(); editing = false; removeView(editRoot); editRoot = null; edFrame = null; sel = null;
        updateFab(); center(); syncMode();
        toast("Layout save ✓ (" + pkg + ")");
    }
}

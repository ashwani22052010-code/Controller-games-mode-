package com.ashu.tiltarcade;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.Settings;
import android.view.Gravity;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/** Glove Touch ka setup: Bluetooth permission + Accessibility chalu karna. */
public class TouchSetupActivity extends Activity {
    TextView status;

    int dp(float v) { return (int) (v * getResources().getDisplayMetrics().density + 0.5f); }
    Button btn(String t, int color, android.view.View.OnClickListener l) {
        Button b = new Button(this); b.setText(t); b.setAllCaps(false); b.setTextColor(Color.WHITE); b.setTextSize(16);
        GradientDrawable g = new GradientDrawable(); g.setColor(color); g.setCornerRadius(dp(14)); b.setBackground(g); b.setOnClickListener(l);
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(56)); p.setMargins(0, dp(10), 0, 0); b.setLayoutParams(p);
        return b;
    }
    TextView txt(String t, float size, boolean bold) {
        TextView v = new TextView(this); v.setText(t); v.setTextColor(Color.WHITE); v.setTextSize(size); if (bold) v.setTypeface(null, android.graphics.Typeface.BOLD);
        v.setPadding(0, dp(8), 0, 0); return v;
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        LinearLayout l = new LinearLayout(this); l.setOrientation(LinearLayout.VERTICAL); l.setPadding(dp(22), dp(28), dp(22), dp(28)); l.setBackgroundColor(0xFF140B24);
        l.addView(txt("Glove Touch", 28, true));
        l.addView(txt("Tilt Glove se KISI BHI game ko khelo. Glove ki harkat screen pe tap, hold, swipe aur joystick ban jaati hai.", 15, false));
        status = txt("", 15, true); status.setTextColor(0xFF3DDCFF); l.addView(status);
        l.addView(btn("1. Bluetooth permission do", 0xFFE63957, v -> askBt()));
        l.addView(btn("2. Accessibility mein 'Glove Touch' chalu karo", 0xFFE63957, v -> startActivity(new Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS))));
        l.addView(btn("Tilt Arcade games kholo", 0xFF3A2C66, v -> startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse("https://ashwani22052010-code.github.io/Controller-games-mode-/")))));
        l.addView(txt("Kaise use karein", 18, true));
        l.addView(txt("• Glove pehle Bluetooth mein 'Tilt Glove 2' naam se pair hona chahiye.\n" +
                "• Accessibility chalu karte hi screen pe gol 'Glove' button aayega (kheench ke kahin bhi rakho).\n" +
                "• Koi bhi game kholo → Glove button → 'Is game ke buttons set karo'.\n" +
                "• '+ Button' dabao, gol button ko game ke button (jump, fire, brake…) ke upar rakho.\n" +
                "• Gol button pe tap karke chuno: Glove ki kaunsi harkat (haath left/right/upar/neeche, pehli/beech/teesri ungli, swing, ya JOYSTICK) aur kya kaam (tap, hold, swipe, double tap).\n" +
                "• Save ✓ — har game ka layout alag yaad rehta hai.\n" +
                "• Khelte waqt haath seedha karke menu se 'Haath center karo'.\n" +
                "• Jis game ka layout bana hai, usme glove khud TOUCH mode mein jaata hai. Baaki apps mein glove apne mode (game / mouse / controller) mein hi rehta hai.\n\n" +
                "Dhyan do: online competitive games (BGMI, Free Fire jaise) mein aise touch tools allowed nahi ho sakte — wahan account ban ho sakta hai. Offline / casual games ke liye use karo.", 14, false));
        ScrollView sv = new ScrollView(this); sv.addView(l); setContentView(sv);
    }

    void askBt() {
        if (Build.VERSION.SDK_INT >= 31) requestPermissions(new String[]{Manifest.permission.BLUETOOTH_CONNECT}, 1);
        else refresh();
    }
    @Override public void onRequestPermissionsResult(int c, String[] p, int[] r) { refresh(); }
    @Override protected void onResume() { super.onResume(); refresh(); }
    void refresh() {
        boolean bt = Build.VERSION.SDK_INT < 31 || checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED;
        boolean acc = GloveTouchService.inst != null;
        status.setText((bt ? "✓ Bluetooth permission" : "✗ Bluetooth permission chahiye") + "\n" + (acc ? "✓ Glove Touch chalu hai" : "✗ Accessibility mein Glove Touch chalu karo")
                + (acc ? (GloveTouchService.inst.connected ? "\n✓ Glove juda hai" : "\n… glove se jod rahe hain") : ""));
    }
}

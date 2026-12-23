// SPDX-License-Identifier: GPL-3.0-or-later
package com.vdesk;

import android.app.Activity;
import android.graphics.Color;
import android.os.Bundle;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import com.sanbuff.virtual.VApp;
import com.sanbuff.virtual.fingerprint.WebFpInjector;

/** Private library profile details. Opening this screen does not change
 * the session profile, the guest process or its persistent storage. */
public final class DeviceProfileEditActivity extends Activity {
    private TextView line(LinearLayout parent, String text, int size) {
        TextView view = new TextView(this);
        view.setText(text);
        view.setTextSize(size);
        view.setTextColor(Color.WHITE);
        view.setPadding(0, 0, 0, size);
        parent.addView(view);
        return view;
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        String key = getIntent().getStringExtra("id");
        String id = key == null || key.isEmpty() || "default".equals(key) ? "p0" : key;
        String apk = getIntent().getStringExtra("apk");
        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(0xff111c2d);
        LinearLayout body = new LinearLayout(this);
        body.setOrientation(LinearLayout.VERTICAL);
        int inset = Math.round(28 * getResources().getDisplayMetrics().density);
        body.setPadding(inset, inset, inset, inset);
        scroll.addView(body);
        setContentView(scroll);
        String label = getIntent().getStringExtra("label");
        line(body, label == null ? "设备档案" : label + "  ·  设备档案", 24);
        Object device = VApp.nativeExc(VApp.NC_PROFILE_SUMMARY, id, null, null);
        Object web = VApp.nativeExc(VApp.NC_PROFILE_WEBSUMMARY, id, null, null);
        line(body, device instanceof String ? (String) device : "未识别的档案 " + id, 17);
        line(body, web instanceof String ? (String) web : "无 WebView 摘要", 17);
        line(body, WebFpInjector.hasScript(id) ? "档案包含网页脚本，预览不会执行" : "无网页脚本", 15);
        TextView status = line(body, "正在检查安装包…", 15);
        Button close = new Button(this);
        close.setText("返回");
        close.setOnClickListener(v -> finish());
        body.addView(close);
        new Thread(() -> {
            String result = ChromiumSslDb.summary(apk);
            runOnUiThread(() -> {
                if (!isFinishing() && !isDestroyed()) status.setText(result);
            });
        }, "ProfileArchive").start();
    }
}

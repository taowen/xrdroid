// SPDX-License-Identifier: GPL-3.0-or-later
package com.vdesk;

import android.app.Activity;
import android.graphics.Color;
import android.os.Bundle;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Spinner;
import android.widget.Toast;
import com.xrdroid.venture.XrComponentFactory;
import com.sanbuff.virtual.VApp;
import com.sanbuff.virtual.fingerprint.WebFpInjector;

/** Private library profile details. Opening this screen does not change
 * the session profile, the guest process or its persistent storage. */
public final class DeviceProfileEditActivity extends Activity {
    private static final String[] NAMES = {
        "系统原生", "华为 nova 4e", "华为 P30 Lite", "荣耀 8X", "华为 nova 3i",
        "华为 P Smart 2019", "荣耀 10 Lite", "荣耀 Play 3", "华为 畅享 9 Plus", "Windows 桌面"
    };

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
        String id = key == null || key.isEmpty() || "default".equals(key) || "native".equals(key) ? "p0" : key;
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
        int current = id.matches("p[0-9]") ? id.charAt(1) - '0' : -1;
        line(body, "当前档案  " + (current < 0 ? id : NAMES[current]) + "   ·   保存后下次冷启动生效", 16);
        String[] summaries = new String[NAMES.length];
        for (int i = 0; i < NAMES.length; i++) {
            String profile = "p" + i;
            Object device = VApp.nativeExc(VApp.NC_PROFILE_SUMMARY, profile, null, null);
            Object web = VApp.nativeExc(VApp.NC_PROFILE_WEBSUMMARY, profile, null, null);
            if (device instanceof String && web instanceof String)
                summaries[i] = device + "\n" + web;
        }
        Spinner choices = new Spinner(this);
        choices.setTag("profile-choices");
        ArrayAdapter<String> adapter = new ArrayAdapter<>(this, android.R.layout.simple_spinner_item, NAMES);
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        choices.setAdapter(adapter);
        choices.setSelection(state == null ? Math.max(0, current) : state.getInt("selection"));
        body.addView(choices);
        boolean routed = getIntent().getBooleanExtra("webViewRenderer", false);
        CheckBox renderer = new CheckBox(this);
        renderer.setTag("webview-route");
        renderer.setText("通过 XRDroid 转发 WebView 渲染服务（实验性）");
        renderer.setChecked(state == null ? routed : state.getBoolean("renderer"));
        body.addView(renderer);
        TextView preview = line(body, "", 17);
        TextView script = line(body, "", 15);
        line(body, "启动时按档案分配进程槽位，应用存档仍共享。此页仅预览 WebView 摘要。", 15);
        Button save = new Button(this);
        save.setText("保存档案");
        save.setTag("profile-save");
        save.setEnabled(false);
        body.addView(save);
        Runnable updateSave = () -> {
            int i = choices.getSelectedItemPosition();
            save.setEnabled(i >= 0 && summaries[i] != null && (i != current || renderer.isChecked() != routed));
        };
        renderer.setOnCheckedChangeListener((button, checked) -> updateSave.run());
        choices.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> parent, android.view.View view, int i, long row) {
                preview.setText(summaries[i] == null ? "未识别的档案 p" + i : summaries[i]);
                script.setText(WebFpInjector.hasScript("p" + i) ? "档案包含网页脚本，预览不会执行" : "无网页脚本");
                updateSave.run();
            }
            @Override public void onNothingSelected(AdapterView<?> parent) { save.setEnabled(false); }
        });
        save.setOnClickListener(v -> {
            String selected = "p" + choices.getSelectedItemPosition();
            boolean enabled = renderer.isChecked();
            renderer.setEnabled(false);
            choices.setEnabled(false);
            save.setEnabled(false);
            new Thread(() -> {
                try {
                    XrComponentFactory.saveDeviceProfile(this, apk, selected, enabled);
                    runOnUiThread(() -> {
                        Toast.makeText(this, "已保存，下次冷启动生效", Toast.LENGTH_SHORT).show();
                        finish();
                    });
                } catch (java.io.IOException | RuntimeException error) {
                    runOnUiThread(() -> {
                        choices.setEnabled(true);
                        renderer.setEnabled(true);
                        save.setEnabled(true);
                        Toast.makeText(this, error.getMessage(), Toast.LENGTH_LONG).show();
                    });
                }
            }, "ProfileSave").start();
        });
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

    @Override protected void onSaveInstanceState(Bundle state) {
        Spinner choices = getWindow().getDecorView().findViewWithTag("profile-choices");
        state.putInt("selection", choices.getSelectedItemPosition());
        CheckBox renderer = getWindow().getDecorView().findViewWithTag("webview-route");
        state.putBoolean("renderer", renderer.isChecked());
        super.onSaveInstanceState(state);
    }
}

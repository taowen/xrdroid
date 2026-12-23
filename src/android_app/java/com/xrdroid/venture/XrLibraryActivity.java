// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.view.Gravity;
import android.view.View;
import android.widget.*;
import java.io.File;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** Independent launcher. Never resolves a guest through the system's installed package list. */
public final class XrLibraryActivity extends Activity {
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private GridLayout grid;
    private TextView status, add, retained;
    private int generation;
    private boolean importing;
    private XrInspection inspection;

    private int dp(int size) { return Math.round(size * getResources().getDisplayMetrics().density); }
    private TextView label(String value, int size, int color) {
        TextView view = new TextView(this);
        view.setText(value);
        view.setTextSize(size);
        view.setTextColor(color);
        view.setGravity(Gravity.CENTER_VERTICAL);
        return view;
    }
    private GradientDrawable panel(int color) {
        GradientDrawable shape = new GradientDrawable();
        shape.setColor(color);
        shape.setCornerRadius(dp(16));
        return shape;
    }
    private void button(View view, int normal, int selected) {
        view.setFocusable(true);
        view.setBackground(panel(normal));
        view.setOnFocusChangeListener((v, focus) -> v.setBackground(panel(focus ? selected : normal)));
        view.setOnHoverListener((v, e) -> {
            v.setBackground(panel(e.getAction() == android.view.MotionEvent.ACTION_HOVER_EXIT ? normal : selected));
            return false;
        });
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        Native.ensure(this);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(0xff101827);
        root.setPadding(dp(32), dp(24), dp(32), dp(12));
        LinearLayout bar = new LinearLayout(this);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        TextView title = label("XRDroid", 26, Color.WHITE);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        bar.addView(title, new LinearLayout.LayoutParams(0, -2, 1));
        retained = label("保留的数据包", 15, Color.WHITE);
        retained.setGravity(Gravity.CENTER);
        button(retained, 0xff1d2b40, 0xff315570);
        retained.setVisibility(View.GONE);
        LinearLayout.LayoutParams dataLayout = new LinearLayout.LayoutParams(dp(136), dp(48));
        dataLayout.setMarginEnd(dp(12));
        bar.addView(retained, dataLayout);
        add = label("＋  导入应用", 16, 0xff062e31);
        add.setGravity(Gravity.CENTER);
        button(add, 0xff67e5cd, 0xffb5fff1);
        add.setOnClickListener(v -> {
            Intent pick = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*")
                    .putExtra(android.provider.DocumentsContract.EXTRA_INITIAL_URI,
                            android.provider.DocumentsContract.buildDocumentUri(
                                    "com.android.externalstorage.documents", "primary:Download"))
                    .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
            try { startActivityForResult(pick, 1); }
            catch (android.content.ActivityNotFoundException e) { status.setText("设备没有可用的文件选择器"); }
        });
        bar.addView(add, dp(146), dp(48));
        root.addView(bar);
        status = label("正在读取应用…", 15, 0xffa9bad2);
        root.addView(status, -1, dp(52));
        ScrollView scroll = new ScrollView(this);
        grid = new GridLayout(this);
        grid.setColumnCount(Math.max(2, Math.min(6, (getResources().getConfiguration().screenWidthDp - 64) / 158)));
        scroll.addView(grid, -1, -2);
        root.addView(scroll, -1, 0);
        ((LinearLayout.LayoutParams)scroll.getLayoutParams()).weight = 1;
        setContentView(root);
    }
    @Override protected void onResume() { super.onResume(); if (!importing) refresh(); }
    @Override protected void onDestroy() {
        if (inspection != null) inspection.close();
        worker.shutdown();
        super.onDestroy();
    }

    @Override protected void onActivityResult(int code, int result, Intent intent) {
        super.onActivityResult(code, result, intent);
        if (code != 1 || result != RESULT_OK || intent == null) return;
        ArrayList<String> uris = new ArrayList<>();
        if (intent.getClipData() != null) {
            for (int i = 0; i < intent.getClipData().getItemCount(); i++) {
                android.net.Uri u = intent.getClipData().getItemAt(i).getUri();
                if (u != null) uris.add(u.toString());
            }
        } else if (intent.getData() != null) uris.add(intent.getDataString());
        if (uris.isEmpty()) return;
        importing = true;
        generation++;
        add.setEnabled(false);
        status.setText("正在导入到 XRDroid…");
        worker.execute(() -> {
            String error = XrPrivateLibrary.importFiles(String.join("\n", uris));
            runOnUiThread(() -> {
                if (isDestroyed()) return;
                importing = false;
                add.setEnabled(true);
                refresh();
                if (error != null) new AlertDialog.Builder(this).setTitle("导入失败").setMessage(error)
                        .setPositiveButton("确定", null).show();
            });
        });
    }

    private void refresh() {
        int token = ++generation;
        worker.execute(() -> {
            File[] dirs = new File(getFilesDir(), "xrdroid").listFiles(f -> !f.isHidden() && f.isDirectory());
            ArrayList<PackageInfo> games = new ArrayList<>();
            ArrayList<String> saved = new ArrayList<>();
            if (dirs != null) {
                Arrays.sort(dirs);
                for (File folder : dirs) {
                    File source = new File(folder, "base.apk");
                    if (!source.isFile()) {
                        if (new File(folder, "retained.json").isFile()) saved.add(folder.getName());
                        continue;
                    }
                    String apk = source.getAbsolutePath();
                    PackageInfo info = getPackageManager().getPackageArchiveInfo(apk,
                            PackageManager.GET_ACTIVITIES | PackageManager.GET_SERVICES
                                    | PackageManager.GET_RECEIVERS | PackageManager.GET_PROVIDERS | PackageManager.GET_META_DATA);
                    if (info == null || !folder.getName().equals(info.packageName)) continue;
                    info.applicationInfo.sourceDir = info.applicationInfo.publicSourceDir = apk;
                    games.add(info);
                }
            }
            runOnUiThread(() -> {
                if (isDestroyed() || token != generation) return;
                retained.setVisibility(saved.isEmpty() ? View.GONE : View.VISIBLE);
                retained.setOnClickListener(v -> showRetained(saved.toArray(new String[0])));
                grid.removeAllViews();
                String failure = XrComponentFactory.takeLaunchError(this);
                if (failure != null) new AlertDialog.Builder(this).setTitle("应用未能启动")
                        .setMessage(failure).setPositiveButton("知道了", null).show();
                status.setText(games.isEmpty() ? "还没有应用。选择 APK 或 ZIP 导入，数据包可以一起选择。"
                        : "我的应用    ·    " + games.size() + "    /    长按查看详情");
                for (PackageInfo game : games) tile(game);
            });
        });
    }

    private void updateLibrary(java.util.function.Supplier<String> operation) {
        worker.execute(() -> {
            String error = operation.get();
            runOnUiThread(() -> {
                if (isDestroyed()) return;
                refresh();
                if (error != null) Toast.makeText(this, error, Toast.LENGTH_LONG).show();
            });
        });
    }

    private void confirmRemoval(PackageInfo game, String name) {
        new AlertDialog.Builder(this).setTitle("移除 " + name + "？")
                .setMessage("保留数据包后，重新导入原 APK 即可恢复。删除数据包会清除其中的文件。应用私有数据和系统应用会保留。")
                .setNegativeButton("取消", null)
                .setNeutralButton("同时删除数据包", (d, which) -> updateLibrary(() ->
                        XrPrivateLibrary.removeGame(game.packageName, game.getLongVersionCode(), false)))
                .setPositiveButton("保留数据包", (d, which) -> updateLibrary(() ->
                        XrPrivateLibrary.removeGame(game.packageName, game.getLongVersionCode(), true)))
                .show();
    }

    private void showRetained(String[] names) {
        new AlertDialog.Builder(this).setTitle("保留的数据包")
                .setItems(names, (dialog, index) -> new AlertDialog.Builder(this)
                        .setTitle(names[index])
                        .setMessage("通过「导入应用」选择原 APK 即可恢复。删除数据包后需要重新获取。")
                        .setNegativeButton("返回", null)
                        .setPositiveButton("删除数据包", (d, which) -> updateLibrary(() ->
                                XrPrivateLibrary.discardRetained(names[index])))
                        .show())
                .setNegativeButton("关闭", null).show();
    }

    private void tile(PackageInfo game) {
        LinearLayout tile = new LinearLayout(this);
        tile.setOrientation(LinearLayout.VERTICAL);
        tile.setGravity(Gravity.CENTER);
        tile.setPadding(dp(8), dp(12), dp(8), dp(8));
        button(tile, 0xff1d2b40, 0xff315570);
        ImageView icon = new ImageView(this);
        icon.setImageDrawable(game.applicationInfo.loadIcon(getPackageManager()));
        tile.addView(icon, dp(70), dp(70));
        String name = game.applicationInfo.loadLabel(getPackageManager()).toString();
        TextView title = label(name, 15, Color.WHITE);
        title.setMaxLines(2);
        title.setEllipsize(android.text.TextUtils.TruncateAt.END);
        title.setGravity(Gravity.CENTER);
        tile.addView(title, -1, dp(50));
        tile.setOnLongClickListener(v -> {
            try {
                XrRuntime.Session current = XrComponentFactory.selection(this);
                if (current != null && game.packageName.equals(current.pkg)
                        && (XrComponentFactory.activeTask(this, current.pkg) != null || XrComponentFactory.guestRunning(this))) {
                    new AlertDialog.Builder(this).setTitle(name)
                            .setMessage(game.packageName + "\n\n退出会关闭当前窗口，未保存的进度可能丢失。")
                            .setNegativeButton("取消", null)
                            .setPositiveButton("退出应用", (dialog, which) -> worker.execute(() ->
                                    XrComponentFactory.finishSession(this, current.id))).show();
                    return true;
                }
            } catch (java.io.IOException e) {
                Toast.makeText(this, e.getMessage(), Toast.LENGTH_LONG).show();
                return true;
            }
            String version = android.text.TextUtils.isEmpty(game.versionName)
                    ? Long.toString(game.getLongVersionCode()) : game.versionName;
            new AlertDialog.Builder(this).setTitle(name).setMessage(game.packageName + "\n" + version)
                    .setNegativeButton("取消", null)
                    .setNeutralButton("设备档案", (d, which) -> {
                        File apk = new File(game.applicationInfo.sourceDir);
                        worker.execute(() -> {
                            org.json.JSONObject config = XrComponentFactory.guestConfig(apk.getParentFile());
                            String id = XrComponentFactory.profileKey(config);
                            runOnUiThread(() -> {
                                if (isFinishing() || isDestroyed()) return;
                                startActivity(new Intent(this, com.vdesk.DeviceProfileEditActivity.class)
                                        .putExtra("id", id).putExtra("apk", apk.getPath())
                                        .putExtra("webViewRenderer", config.optBoolean("webViewRenderer"))
                                        .putExtra("label", name));
                            });
                        });
                    })
                    .setPositiveButton("从私有库移除", (d, which) -> confirmRemoval(game, name)).show();
            return true;
        });
        tile.setOnClickListener(v -> {
            try {
                if (XrComponentFactory.resumeExisting(this, game.packageName)) return;
            } catch (java.io.IOException e) {
                Toast.makeText(this, e.getMessage(), Toast.LENGTH_LONG).show();
                return;
            }
            if (inspection != null) inspection.close();
            TextView message = label("正在检查应用入口…", 15, 0xffc8d8ed);
            message.setPadding(dp(24), dp(16), dp(24), dp(12));
            AlertDialog dialog = new AlertDialog.Builder(this).setTitle(name).setView(message)
                    .setNegativeButton("取消", null).setPositiveButton("信任并启动", null).create();
            dialog.show();
            Button launch = dialog.getButton(AlertDialog.BUTTON_POSITIVE);
            launch.setEnabled(false);
            XrInspection request = new XrInspection(this, game, (entry, error) -> {
                if (!dialog.isShowing()) return;
                if (error != null || entry == null) {
                    message.setText("入口检查失败\n" + error);
                    return;
                }
                message.setText(game.packageName + "\n\n游戏在独立进程中运行，与 Venture 共享权限，可能访问账号和文件。请只启动可信应用。");
                launch.setEnabled(true);
                launch.setOnClickListener(b -> {
                    launch.setEnabled(false);
                    message.setText("正在为头显准备游戏…");
                    worker.execute(() -> {
                        final String imageId;
                        try {
                            imageId = XrPrivateLibrary.prepare(game, entry.panel);
                        } catch (java.io.IOException e) {
                            runOnUiThread(() -> {
                                if (!dialog.isShowing()) return;
                                message.setText(e.getMessage());
                                launch.setEnabled(true);
                            });
                            return;
                        }
                        runOnUiThread(() -> {
                            if (isDestroyed() || !dialog.isShowing()) return;
                            try {
                                XrComponentFactory.launch(this, game, entry, imageId);
                                dialog.dismiss();
                            } catch (Exception e) {
                                message.setText(e.toString());
                                launch.setEnabled(true);
                            }
                        });
                    });
                });
            });
            inspection = request;
            dialog.setOnDismissListener(d -> request.close());
            request.start();
        });
        GridLayout.LayoutParams lp = new GridLayout.LayoutParams();
        lp.width = dp(Math.max(100, (getResources().getConfiguration().screenWidthDp - 64) / grid.getColumnCount() - 16));
        lp.height = dp(150);
        lp.setMargins(dp(6), dp(6), dp(6), dp(6));
        grid.addView(tile, lp);
    }
}

// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.stub;

import android.R;
import android.content.ComponentName;
import android.content.Context;
import android.content.pm.PackageManager;
import android.content.res.ColorStateList;
import android.graphics.drawable.Drawable;
import android.text.TextUtils;
import android.view.ViewGroup;
import android.view.animation.DecelerateInterpolator;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

/** Original Sanbuff first-frame splash shown by StubActivity.onCreate. */
public class SplashView extends FrameLayout {
    public static final long FADE_IN_MS = 240;
    public static final long FADE_OUT_MS = 180;
    private static final int SPLASH_BG = -15329245;
    private ViewGroup mContent;
    private ImageView mIcon;

    public static SplashView forTarget(Context context, String pkg, String cls, String label) {
        if (label == null || label.trim().isEmpty()) label = labelOf(context, pkg);
        return new SplashView(context, iconOf(context, pkg, cls), label);
    }

    public SplashView(Context context, Drawable drawable, String label) {
        super(context);
        float density = getResources().getDisplayMetrics().density;
        setBackgroundColor(SPLASH_BG);
        LinearLayout content = new LinearLayout(context);
        content.setOrientation(LinearLayout.VERTICAL);
        content.setGravity(android.view.Gravity.CENTER);
        mContent = content;
        LayoutParams center = new LayoutParams(LayoutParams.WRAP_CONTENT,
                LayoutParams.WRAP_CONTENT);
        center.gravity = android.view.Gravity.CENTER;
        addView(content, center);
        if (drawable != null) {
            ImageView icon = new ImageView(context);
            mIcon = icon;
            icon.setImageDrawable(drawable);
            int size = (int) (76.0f * density);
            content.addView(icon, new LinearLayout.LayoutParams(size, size));
        }
        if (label != null && !label.trim().isEmpty()) {
            TextView text = new TextView(context);
            text.setText(label);
            text.setTextSize(17.0f);
            text.setTextColor(-1446925);
            text.setMaxLines(1);
            text.setEllipsize(TextUtils.TruncateAt.END);
            text.setMaxWidth((int) (240.0f * density));
            LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT);
            params.topMargin = (int) (12.0f * density);
            content.addView(text, params);
        }
        ProgressBar progress = new ProgressBar(context, null, android.R.attr.progressBarStyle);
        progress.setIndeterminateTintList(ColorStateList.valueOf(-1));
        int size = (int) (36.0f * density);
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(size, size);
        params.topMargin = (int) (density * 24.0f);
        content.addView(progress, params);
    }

    public void setContentScale(float scale) {
        if (mContent == null) return;
        mContent.setScaleX(scale);
        mContent.setScaleY(scale);
    }

    public void playEnter() {
        if (mIcon == null) return;
        mIcon.setScaleX(0.88f);
        mIcon.setScaleY(0.88f);
        mIcon.animate().scaleX(1.0f).scaleY(1.0f).setDuration(320L)
                .setInterpolator(new DecelerateInterpolator()).start();
    }

    public void playExit() {
        animate().alpha(0.0f).setDuration(180L).start();
    }

    private static Drawable iconOf(Context context, String pkg, String cls) {
        if (context == null || pkg == null || pkg.trim().isEmpty()) return null;
        PackageManager pm = context.getPackageManager();
        if (cls != null) {
            try {
                if (!cls.trim().isEmpty())
                    return pm.getActivityIcon(new ComponentName(pkg, cls));
            } catch (Throwable ignored) {}
        }
        try {
            return pm.getApplicationIcon(pkg);
        } catch (Throwable ignored) {
            try {
                return context.getDrawable(android.R.drawable.sym_def_app_icon);
            } catch (Throwable ignored2) {}
        }
        return null;
    }

    private static String labelOf(Context context, String pkg) {
        if (context != null && pkg != null && !pkg.trim().isEmpty()) {
            try {
                PackageManager pm = context.getPackageManager();
                return String.valueOf(pm.getApplicationInfo(pkg, 0).loadLabel(pm));
            } catch (Throwable ignored) {}
        }
        return null;
    }
}

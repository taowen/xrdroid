// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.Intent;
import android.content.UriPermission;
import android.content.pm.ProviderInfo;
import android.database.Cursor;
import android.net.Uri;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;

/**
 * Multi-directory Game Data Folder manager (matching legacy XRDroid behavior).
 * Users can keep some games on internal PICO storage and others on an external
 * USB drive (via SAF ACTION_OPEN_DOCUMENT_TREE). Folders are searched in list
 * order; the first directory containing a non-empty <packageName>/ subfolder
 * wins and is mounted zero-copy via GameDataMounter and seccomp-bpf.
 */
public final class GameDataDirs {
    private static final String TAG = "XRdroid";
    private static final String STORE_FILE = "game_data_dirs.json";
    private static final String LEGACY_LOCAL_FOLDER = "xrdroid";
    private static final String LEGACY_LOCAL_TREE_ID = "primary:Download/" + LEGACY_LOCAL_FOLDER;
    private static final String EXTERNAL_STORAGE_PROVIDER = "com.android.externalstorage.documents";
    private static final int READ_FLAG = Intent.FLAG_GRANT_READ_URI_PERMISSION;

    private GameDataDirs() {}

    private static File storeFile(Context context) {
        return new File(context.getFilesDir(), STORE_FILE);
    }

    // First run before explicit configuration: Download/xrdroid is the default
    // game data folder, and is exposed when it already exists.
    @SuppressWarnings("deprecation")
    private static File legacyLocalDir() {
        return new File(Environment.getExternalStoragePublicDirectory(
                Environment.DIRECTORY_DOWNLOADS), LEGACY_LOCAL_FOLDER);
    }

    static List<String> load(Context context) {
        List<String> result = new ArrayList<>();
        File file = storeFile(context);
        if (file.isFile()) {
            try {
                byte[] bytes = readAll(file);
                JSONArray array = new JSONArray(new String(bytes, StandardCharsets.UTF_8));
                for (int i = 0; i < array.length(); ++i) {
                    String item = array.optString(i, "");
                    if (!item.isEmpty() && !result.contains(item)) result.add(item);
                }
                return result;
            } catch (IOException | JSONException e) {
                Log.w(TAG, "Could not read " + STORE_FILE, e);
                return result;
            }
        }
        File local = legacyLocalDir();
        if (local.isDirectory()) result.add(Uri.fromFile(local).toString());
        return result;
    }

    private static void save(Context context, List<String> entries) throws IOException {
        File target = storeFile(context);
        File parent = target.getParentFile();
        if (parent != null && !parent.isDirectory()) parent.mkdirs();
        JSONArray array = new JSONArray();
        for (String entry : entries) array.put(entry);
        Path temp = Files.createTempFile(parent.toPath(), "gdd-", ".tmp");
        try {
            Files.write(temp, array.toString().getBytes(StandardCharsets.UTF_8));
            Files.move(temp, target.toPath(),
                    StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(temp);
        }
    }

    private static byte[] readAll(File file) throws IOException {
        long len = file.length();
        if (len <= 0 || len > 1024 * 1024) return "[]".getBytes(StandardCharsets.UTF_8);
        byte[] buf = new byte[(int) len];
        try (InputStream in = new FileInputStream(file)) {
            int off = 0;
            while (off < buf.length) {
                int r = in.read(buf, off, buf.length - off);
                if (r < 0) break;
                off += r;
            }
            if (off == buf.length) return buf;
            byte[] trimmed = new byte[off];
            System.arraycopy(buf, 0, trimmed, 0, off);
            return trimmed;
        }
    }

    private static String[] folderLabel(Context context, Uri uri) {
        String scheme = uri.getScheme();
        boolean isFile = "file".equals(scheme);
        boolean isExtStorage = EXTERNAL_STORAGE_PROVIDER.equals(uri.getAuthority());
        String location;
        String relPath;
        if (isFile) {
            String raw = uri.getPath();
            if (raw == null) raw = "";
            String internal = "/storage/emulated/0/";
            if (raw.startsWith(internal)) {
                location = "On this device";
                relPath = raw.substring(internal.length());
            } else if (raw.startsWith("/sdcard/")) {
                location = "On this device";
                relPath = raw.substring("/sdcard/".length());
            } else {
                location = "Local folder";
                relPath = raw;
            }
        } else {
            String treeId;
            try {
                treeId = DocumentsContract.getTreeDocumentId(uri);
            } catch (IllegalArgumentException e) {
                treeId = uri.getLastPathSegment() == null ? "" : uri.getLastPathSegment();
            }
            if (isExtStorage) {
                int colon = treeId.indexOf(':');
                String volume = colon >= 0 ? treeId.substring(0, colon) : treeId;
                relPath = colon >= 0 ? treeId.substring(colon + 1) : "";
                location = "primary".equals(volume) ? "On this device" : volume;
            } else {
                String auth = uri.getAuthority() == null ? "" : uri.getAuthority();
                ProviderInfo pi = context.getPackageManager().resolveContentProvider(auth, 0);
                CharSequence label = pi != null ? pi.loadLabel(context.getPackageManager()) : null;
                location = (label != null && label.length() > 0) ? label.toString() : auth;
                relPath = treeId;
            }
        }
        String trimmed = relPath;
        while (trimmed.endsWith("/")) trimmed = trimmed.substring(0, trimmed.length() - 1);
        int slash = trimmed.lastIndexOf('/');
        String name = (slash >= 0 ? trimmed.substring(slash + 1) : trimmed);
        if (name.isEmpty()) name = location;
        return new String[]{name, location, trimmed};
    }

    static boolean hasPersistedRead(Context context, Uri tree) {
        List<UriPermission> perms = context.getContentResolver().getPersistedUriPermissions();
        for (int i = 0; i < perms.size(); ++i) {
            UriPermission p = perms.get(i);
            if (p.getUri().equals(tree) && p.isReadPermission()) return true;
        }
        return false;
    }

    // A queue entry stores the URI, never a list index or an arbitrary output path.
    public static String importRoot(Context context, String selected) {
        List<String> entries = load(context);
        File dir;
        if (!selected.isEmpty()) {
            if (!entries.contains(selected)) return null;
            dir = directPathFor(Uri.parse(selected));
        } else if (entries.size() == 1) {
            dir = directPathFor(Uri.parse(entries.get(0)));
        } else if (entries.isEmpty() && !storeFile(context).isFile()) {
            dir = legacyLocalDir();
            if (!dir.isDirectory() && !dir.mkdirs()) return null;
        } else {
            // No implicit first choice for unattended or legacy jobs.
            return null;
        }
        return writable(dir) ? dir.getAbsolutePath() : null;
    }

    private static boolean writable(File dir) {
        return dir != null && dir.isDirectory() && dir.canRead() && dir.canWrite();
    }

    static File directPathFor(Uri uri) {
        if ("file".equals(uri.getScheme())) {
            String p = uri.getPath();
            return (p == null || p.isEmpty()) ? null : new File(p);
        }
        if (EXTERNAL_STORAGE_PROVIDER.equals(uri.getAuthority())) {
            try {
                String treeId = DocumentsContract.getTreeDocumentId(uri);
                if (treeId.startsWith("primary:")) {
                    String rel = treeId.substring("primary:".length());
                    return new File("/storage/emulated/0", rel);
                }
            } catch (IllegalArgumentException e) {
                return null;
            }
        }
        return null;
    }

    private static boolean isAccessible(Context context, Uri uri) {
        if ("file".equals(uri.getScheme())) {
            File dir = directPathFor(uri);
            return dir != null && dir.isDirectory() && dir.canRead();
        }
        if (!hasPersistedRead(context, uri)) return false;
        try {
            String treeId = DocumentsContract.getTreeDocumentId(uri);
            Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(uri, treeId);
            try (Cursor c = context.getContentResolver().query(children, GameDataMounter.DOC_COLUMNS, null, null, null)) {
                return c != null;
            }
        } catch (Exception e) {
            return false;
        }
    }

    public static String listJson(Context context) {
        JSONArray out = new JSONArray();
        List<String> entries = load(context);
        for (int i = 0; i < entries.size(); ++i) {
            String text = entries.get(i);
            Uri uri = Uri.parse(text);
            String[] label = folderLabel(context, uri);
            try {
                JSONObject row = new JSONObject();
                row.put("uri", text);
                row.put("name", label[0]);
                row.put("location", label[1]);
                row.put("path", label[2]);
                row.put("accessible", isAccessible(context, uri));
                row.put("writable", writable(directPathFor(uri)));
                out.put(row);
            } catch (JSONException e) {
                Log.w(TAG, "Skipping malformed game data dir entry", e);
            }
        }
        return out.toString();
    }

    private static boolean isLegacyLocalTree(Uri tree) {
        if (!EXTERNAL_STORAGE_PROVIDER.equals(tree.getAuthority())) return false;
        try {
            return LEGACY_LOCAL_TREE_ID.equals(DocumentsContract.getTreeDocumentId(tree));
        } catch (IllegalArgumentException e) {
            return false;
        }
    }

    public static boolean add(Context context, String uriStr) {
        if (uriStr == null || uriStr.isEmpty()) return false;
        try {
            Uri uri;
            if (uriStr.startsWith("/")) {
                uri = Uri.fromFile(new File(uriStr).getCanonicalFile());
            } else {
                uri = Uri.parse(uriStr);
            }
            String normalized;
            if ("file".equals(uri.getScheme())) {
                String p = uri.getPath();
                if (p == null || p.isEmpty()) return false;
                normalized = Uri.fromFile(new File(p).getCanonicalFile()).toString();
            } else if ("content".equals(uri.getScheme()) && DocumentsContract.isTreeUri(uri)) {
                boolean already = hasPersistedRead(context, uri);
                try {
                    context.getContentResolver().takePersistableUriPermission(uri, READ_FLAG);
                } catch (SecurityException e) {
                    if (!already) {
                        Log.w(TAG, "Cannot persist read grant for " + uri, e);
                        return false;
                    }
                }
                normalized = uri.toString();
                List<String> current = load(context);
                if (!current.contains(normalized)) {
                    List<String> updated = new ArrayList<>();
                    boolean replacedLegacy = false;
                    if (isLegacyLocalTree(uri)) {
                        for (String item : current) {
                            if ("file".equals(Uri.parse(item).getScheme()) && item.endsWith("/" + LEGACY_LOCAL_FOLDER)) {
                                updated.add(normalized);
                                replacedLegacy = true;
                            } else {
                                updated.add(item);
                            }
                        }
                    }
                    if (!replacedLegacy) {
                        updated.addAll(current);
                        updated.add(normalized);
                    }
                    try {
                        save(context, updated);
                    } catch (IOException e) {
                        if (!already) releasePermission(context, uri);
                        throw e;
                    }
                }
                return true;
            } else {
                return false;
            }
            List<String> current = load(context);
            if (!current.contains(normalized)) {
                current.add(normalized);
                save(context, current);
            }
            return true;
        } catch (Exception e) {
            Log.w(TAG, "Cannot add game data folder: " + uriStr, e);
            return false;
        }
    }

    public static boolean remove(Context context, String uriStr) {
        if (uriStr == null || uriStr.isEmpty()) return false;
        try {
            List<String> current = load(context);
            boolean removed = current.remove(uriStr);
            if (!removed) {
                Uri target = Uri.parse(uriStr);
                for (int i = current.size() - 1; i >= 0; --i) {
                    if (Uri.parse(current.get(i)).equals(target)) {
                        current.remove(i);
                        removed = true;
                    }
                }
            }
            save(context, current);
            Uri uri = Uri.parse(uriStr);
            if ("content".equals(uri.getScheme()) && DocumentsContract.isTreeUri(uri)) {
                releasePermission(context, uri);
            }
            return true;
        } catch (Exception e) {
            Log.w(TAG, "Cannot remove game data folder: " + uriStr, e);
            return false;
        }
    }

    private static void releasePermission(Context context, Uri tree) {
        try {
            if (hasPersistedRead(context, tree)) {
                context.getContentResolver().releasePersistableUriPermission(tree, READ_FLAG);
            }
        } catch (Exception e) {
            Log.w(TAG, "Could not release read permission for " + tree, e);
        }
    }

    public static String findForPackage(Context context, String packageName) {
        if (packageName == null || packageName.isEmpty()) return "";
        List<String> entries = load(context);
        for (int i = 0; i < entries.size(); ++i) {
            Uri uri = Uri.parse(entries.get(i));
            try {
                boolean found = false;
                File direct = directPathFor(uri);
                if (direct != null) {
                    found = GameDataMounter.hasFilesInLocalDir(new File(direct, packageName));
                } else if ("content".equals(uri.getScheme())) {
                    found = GameDataMounter.hasFilesInDocTree(context, uri, packageName);
                }
                if (found) {
                    String[] label = folderLabel(context, uri);
                    String pathPart = label[2].isEmpty()
                            ? packageName
                            : (label[2] + "/" + packageName);
                    return label[1] + " \u00b7 " + pathPart;
                }
            } catch (Exception e) {
                Log.w(TAG, "Cannot inspect game data dir " + uri + " for " + packageName, e);
            }
        }
        return "";
    }

    /**
     * Searches configured game data folders in priority order and mounts the
     * first non-empty <guestPkg>/ directory via seccomp-bpf. Returns null when
     * no configured folder holds data for this game.
     */
    public static File mountForGuest(Context appCtx, String guestPkg) {
        return GameDataMounter.mountForGuest(appCtx, guestPkg);
    }
}

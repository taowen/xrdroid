// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.ContentResolver;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.os.Process;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * Traverses local and SAF document-tree game data folders and mounts the
 * matching <packageName>/ directory zero-copy via seccomp-bpf (path or fd-backed).
 * Split out of GameDataDirs.java.
 */
final class GameDataMounter {
    private static final String TAG = "XRdroid";
    // Keep mounts under cache/virtual/ so hostCache's skip_venture rule exempts them.
    private static final String MOUNT_ROOT_NAME = "virtual/external-game-data";
    private static final int MAX_EXPANSIONS = 256;
    static final String[] DOC_COLUMNS = {
            Document.COLUMN_DOCUMENT_ID,
            Document.COLUMN_DISPLAY_NAME,
            Document.COLUMN_MIME_TYPE,
            Document.COLUMN_SIZE
    };

    private GameDataMounter() {}

    static boolean hasFilesInLocalDir(File dir) {
        if (dir == null || !dir.isDirectory() || !dir.canRead()) return false;
        ArrayDeque<File> queue = new ArrayDeque<>();
        queue.add(dir);
        while (!queue.isEmpty()) {
            File cur = queue.removeFirst();
            File[] children = cur.listFiles();
            if (children == null) continue;
            for (File child : children) {
                if (child.isFile()) return true;
                if (child.isDirectory()) queue.add(child);
            }
        }
        return false;
    }

    private static final class DocEntry {
        final String id;
        final String name;
        final boolean directory;
        final long size;

        DocEntry(String id, String name, boolean directory, long size) {
            this.id = id;
            this.name = name;
            this.directory = directory;
            this.size = size;
        }
    }

    private static List<DocEntry> docChildren(ContentResolver resolver, Uri tree, String parentId)
            throws IOException {
        Uri uri = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parentId);
        List<DocEntry> out = new ArrayList<>();
        try (Cursor c = resolver.query(uri, DOC_COLUMNS, null, null, null)) {
            if (c == null) throw new IOException("Document provider unavailable");
            while (c.moveToNext()) {
                String id = c.getString(0);
                String name = c.getString(1);
                String mime = c.getString(2);
                long size = c.isNull(3) ? 0L : Math.max(0L, c.getLong(3));
                if (name == null || name.isEmpty() || ".".equals(name) || "..".equals(name)
                        || name.indexOf('/') >= 0) {
                    continue;
                }
                out.add(new DocEntry(id, name, Document.MIME_TYPE_DIR.equals(mime), size));
            }
        }
        return out;
    }

    private static String findDocPackageId(Context context, Uri tree, String packageName)
            throws IOException {
        if (!GameDataDirs.hasPersistedRead(context, tree)) return null;
        String rootId = DocumentsContract.getTreeDocumentId(tree);
        List<DocEntry> top = docChildren(context.getContentResolver(), tree, rootId);
        for (int i = 0; i < top.size(); ++i) {
            DocEntry entry = top.get(i);
            if (entry.directory && packageName.equals(entry.name)) return entry.id;
        }
        return null;
    }

    static boolean hasFilesInDocTree(Context context, Uri tree, String packageName)
            throws IOException {
        String pkgId = findDocPackageId(context, tree, packageName);
        if (pkgId == null) return false;
        ContentResolver resolver = context.getContentResolver();
        ArrayDeque<String> queue = new ArrayDeque<>();
        Set<String> visited = new HashSet<>();
        queue.add(pkgId);
        while (!queue.isEmpty()) {
            String id = queue.removeFirst();
            if (!visited.add(id)) continue;
            List<DocEntry> children = docChildren(resolver, tree, id);
            for (int i = 0; i < children.size(); ++i) {
                DocEntry entry = children.get(i);
                if (!entry.directory) return true;
                queue.add(entry.id);
            }
        }
        return false;
    }

    private static void deleteRecursive(File file) {
        if (file == null || !file.exists()) return;
        if (file.isDirectory() && !Files.isSymbolicLink(file.toPath())) {
            file.setWritable(true);
            File[] children = file.listFiles();
            if (children != null) {
                for (File child : children) deleteRecursive(child);
            }
        } else {
            file.setWritable(true);
        }
        file.delete();
    }

    private static void cleanupDeadMounts(File parent) {
        File[] items = parent.listFiles();
        if (items == null) return;
        for (File item : items) {
            int pid;
            try {
                pid = Integer.parseInt(item.getName());
            } catch (NumberFormatException e) {
                continue;
            }
            if (pid <= 0 || pid == Process.myPid()) continue;
            try {
                Os.kill(pid, 0);
            } catch (ErrnoException e) {
                if (e.errno == OsConstants.ESRCH) deleteRecursive(item);
            }
        }
    }

    private static File createMarker(File dest) throws IOException {
        File parent = dest.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
            throw new IOException("Cannot create marker dir: " + parent);
        }
        if (dest.exists()) {
            dest.setWritable(true);
            dest.delete();
        }
        if (!dest.createNewFile()) throw new IOException("Cannot create marker file: " + dest);
        dest.setWritable(false);
        return dest;
    }

    private static File mountLocal(File sourceRoot, File mountRoot, String guestPkg)
            throws IOException {
        File pkgDir = new File(sourceRoot, guestPkg);
        if (!hasFilesInLocalDir(pkgDir)) return null;
        deleteRecursive(mountRoot);
        if (!mountRoot.mkdirs()) throw new IOException("Cannot create external mount dir");
        int count = 0;
        int registered = 0;
        ArrayDeque<File[]> queue = new ArrayDeque<>();
        queue.add(new File[]{pkgDir, mountRoot});
        while (!queue.isEmpty()) {
            File[] pair = queue.removeFirst();
            File[] children = pair[0].listFiles();
            if (children == null) continue;
            for (File child : children) {
                File dest = new File(pair[1], child.getName());
                if (child.isDirectory()) {
                    if (!dest.isDirectory() && !dest.mkdirs()) continue;
                    queue.add(new File[]{child, dest});
                } else if (child.isFile()) {
                    long size = child.length();
                    if (size == 0) {
                        createMarker(dest);
                    } else if (registered < MAX_EXPANSIONS) {
                        File marker = createMarker(dest);
                        SandboxRuntime.registerExpansion(marker.getPath(), child.getAbsolutePath());
                        ++registered;
                    } else {
                        Files.createSymbolicLink(dest.toPath(), child.toPath());
                    }
                    ++count;
                }
            }
        }
        if (count == 0) {
            deleteRecursive(mountRoot);
            return null;
        }
        Log.i(TAG, "Mounted " + count + " local game data file(s) (" + registered
                + " via seccomp) from " + pkgDir.getPath());
        return mountRoot;
    }

    private static File mountDocumentTree(Context context, Uri tree, File mountRoot, String guestPkg)
            throws IOException {
        String pkgId = findDocPackageId(context, tree, guestPkg);
        if (pkgId == null) return null;
        ContentResolver resolver = context.getContentResolver();
        deleteRecursive(mountRoot);
        if (!mountRoot.mkdirs()) throw new IOException("Cannot create external mount dir");
        int count = 0;
        int registered = 0;
        ArrayDeque<Object[]> queue = new ArrayDeque<>();
        Set<String> visited = new HashSet<>();
        visited.add(pkgId);
        queue.add(new Object[]{pkgId, mountRoot});
        while (!queue.isEmpty()) {
            Object[] pair = queue.removeFirst();
            String docId = (String) pair[0];
            File dir = (File) pair[1];
            List<DocEntry> children = docChildren(resolver, tree, docId);
            for (int i = 0; i < children.size(); ++i) {
                DocEntry entry = children.get(i);
                File dest = new File(dir, entry.name);
                if (entry.directory) {
                    if (!visited.add(entry.id)) continue;
                    if (!dest.isDirectory() && !dest.mkdirs()) continue;
                    queue.add(new Object[]{entry.id, dest});
                } else if (entry.size == 0) {
                    createMarker(dest);
                    ++count;
                } else if (registered < MAX_EXPANSIONS) {
                    Uri fileUri = DocumentsContract.buildDocumentUriUsingTree(tree, entry.id);
                    ParcelFileDescriptor pfd = resolver.openFileDescriptor(fileUri, "r");
                    if (pfd == null) {
                        Log.w(TAG, "SAF returned null fd for " + entry.name);
                        continue;
                    }
                    File marker = createMarker(dest);
                    int fd = pfd.detachFd();
                    SandboxRuntime.registerExpansionFd(marker.getPath(), fd);
                    ++registered;
                    ++count;
                } else {
                    Log.w(TAG, "Skipped SAF game data file beyond " + MAX_EXPANSIONS + ": " + entry.name);
                }
            }
        }
        if (count == 0) {
            deleteRecursive(mountRoot);
            return null;
        }
        Log.i(TAG, "Mounted " + count + " SAF game data file(s) (" + registered
                + " fd-backed via seccomp) from " + tree + " for " + guestPkg);
        return mountRoot;
    }

    static File mountForGuest(Context appCtx, String guestPkg) {
        if (guestPkg == null || guestPkg.isEmpty()) return null;
        List<String> entries = GameDataDirs.load(appCtx);
        if (entries.isEmpty()) return null;
        File parent = new File(appCtx.getCacheDir(), MOUNT_ROOT_NAME);
        if (!parent.isDirectory()) parent.mkdirs();
        cleanupDeadMounts(parent);
        File mountRoot = new File(parent, String.valueOf(Process.myPid()));
        for (int i = 0; i < entries.size(); ++i) {
            Uri uri = Uri.parse(entries.get(i));
            try {
                File mounted = null;
                File direct = GameDataDirs.directPathFor(uri);
                if (direct != null) {
                    mounted = mountLocal(direct, mountRoot, guestPkg);
                }
                if (mounted == null && "content".equals(uri.getScheme())) {
                    mounted = mountDocumentTree(appCtx, uri, mountRoot, guestPkg);
                }
                if (mounted != null) return mounted;
            } catch (Exception e) {
                Log.w(TAG, "Skipping game data folder " + uri + " for " + guestPkg, e);
                deleteRecursive(mountRoot);
            }
        }
        return null;
    }
}

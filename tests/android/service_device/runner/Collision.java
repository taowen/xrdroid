// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.serviceprobe;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.net.Uri;

/** Different UID, same names as the guest's private provider and exported alias. */
public final class Collision extends ContentProvider {
    @Override public boolean onCreate() { return true; }
    @Override public Cursor query(Uri uri, String[] projection, String selection,
            String[] args, String order) { throw new AssertionError(); }
    @Override public String getType(Uri uri) { return null; }
    @Override public Uri insert(Uri uri, ContentValues values) { throw new AssertionError(); }
    @Override public int update(Uri uri, ContentValues values, String where, String[] args) {
        throw new AssertionError();
    }
    @Override public int delete(Uri uri, String where, String[] args) { throw new AssertionError(); }
}

// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import dalvik.system.DelegateLastClassLoader;
import java.io.IOException;
import java.io.InputStream;
import java.net.URL;
import java.util.Enumeration;

/**
 * Guest class loader for the private image.
 *
 * Standard Android component creation goes through AppComponentFactory, but
 * third-party hook frameworks can instantiate manifest components by loading
 * the component class name from this loader and calling newInstance().  The
 * manifest component names (XrPanelActivityN, XrChildActivity..., XrService...,
 * ...) are host slots, not real guest classes, so resolve them to the bound
 * subclass of the current guest target just like XrComponentFactory does.
 *
 * DelegateLastClassLoader is final in current Android releases, so this wraps
 * one instead of extending it.
 */
final class XrGuestClassLoader extends ClassLoader {
    private final DelegateLastClassLoader guest;

    XrGuestClassLoader(String dexPath, String librarySearchPath, ClassLoader parent) {
        super(parent);
        guest = new DelegateLastClassLoader(dexPath, librarySearchPath, parent);
    }

    @Override protected Class<?> loadClass(String name, boolean resolve)
            throws ClassNotFoundException {
        if (name != null && name.startsWith("com.xrdroid.venture.")) {
            Class<?> bound = XrComponentFactory.interceptHostComponentClass(name, this);
            if (bound != null) return bound;
        }
        return guest.loadClass(name);
    }

    @Override public URL getResource(String name) { return guest.getResource(name); }

    @Override public Enumeration<URL> getResources(String name) throws IOException {
        return guest.getResources(name);
    }

    @Override public InputStream getResourceAsStream(String name) {
        return guest.getResourceAsStream(name);
    }

    @Override protected String findLibrary(String name) { return guest.findLibrary(name); }

    @Override public String toString() { return "XrGuestClassLoader[" + guest + "]"; }
}

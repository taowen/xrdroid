// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.results;

import android.content.Intent;
import android.os.Binder;
import android.os.IBinder;
import android.os.Parcel;
import android.os.RemoteException;
import java.lang.reflect.Proxy;
import java.util.List;

public final class Run {
    private static native boolean schedule(Object tx);
    private static native int rank(Intent incoming, Intent saved);
    private static native boolean deliverTwice(Recipient recipient, Intent data, boolean throwsOnce);
    public static final class Recipient extends android.app.Activity {
        int count;
        boolean framework;
        Intent received;
        boolean crash;
        @Override protected void onActivityResult(int request, int result, Intent data) {
            count++;
            for (StackTraceElement frame : Thread.currentThread().getStackTrace())
                if ("android.app.Activity".equals(frame.getClassName())
                        && "dispatchActivityResult".equals(frame.getMethodName())) framework = true;
            check(request == 42 && result == RESULT_OK);
            received = data;
            if (crash) throw new IllegalStateException("after side effect");
        }
    }
    private static int calls;
    private static boolean fail;
    public static final class Legacy {
        public void schedule() {
            calls++;
            if (fail) throw new IllegalStateException("fixture");
        }
    }
    private static void check(boolean ok) {
        if (!ok) throw new AssertionError("calls=" + calls + " fail=" + fail);
    }
    public static void main(String[] args) throws Exception {
        System.load(args[0] + "/libresults.so");
        if (android.os.Looper.myLooper() == null) android.os.Looper.prepare();
        for (boolean crash : new boolean[]{false,true}) {
            Recipient recipient = new Recipient();
            // ActivityThread normally supplies this during attach. API 36
            // records the class name at the end of dispatchActivityResult.
            java.lang.reflect.Field component = android.app.Activity.class.getDeclaredField("mComponent");
            component.setAccessible(true);
            component.set(recipient, new android.content.ComponentName("com.xrdroid.results", Recipient.class.getName()));
            recipient.crash = crash;
            Intent payload = new Intent("once");
            check(deliverTwice(recipient, payload, crash));
            check(recipient.count == 1 && recipient.received == payload);
            if (!recipient.framework) {
                System.out.println("FAIL guest dispatchActivityResult missing");
                return;
            }
        }
        Class<?> client = Class.forName("android.app.IApplicationThread");
        Class<?> tx = Class.forName("android.app.servertransaction.ClientTransaction");
        Class<?> item = Class.forName("android.app.servertransaction.ActivityResultItem");
        Class<?> base = Class.forName("android.app.servertransaction.ClientTransactionItem");
        Class<?> info = Class.forName("android.app.ResultInfo");
        Intent data = new Intent("probe").putExtra("nested", new Intent("child"));
        Object result = info.getConstructor(String.class,int.class,int.class,Intent.class)
                .newInstance(null, 42, -1, data);
        Object callback = item.getConstructor(IBinder.class,List.class)
                .newInstance(new Binder(), List.of(result));
        Object thread = Proxy.newProxyInstance(Run.class.getClassLoader(),new Class[]{client},
                (proxy,method,params) -> {
                    if (method.getName().equals("asBinder")) return new Binder();
                    if (method.getName().equals("toString")) return "fixture";
                    if (!method.getName().equals("scheduleTransaction")) throw new AssertionError(method);
                    calls++;
                    if (fail) throw new RemoteException("fixture");
                    List<?> items = (List<?>)tx.getMethod("getTransactionItems").invoke(params[0]);
                    check(items.size() == 1 && items.get(0) == callback);
                    var field = item.getDeclaredField("mResultInfoList");
                    field.setAccessible(true);
                    Object received = ((List<?>)field.get(callback)).get(0);
                    check(info.getField("mData").get(received) == data);
                    return null;
                });
        for (boolean error : new boolean[]{false,true}) {
            fail = error;
            Object transaction = tx.getConstructor(client).newInstance(thread);
            tx.getMethod("addTransactionItem",base).invoke(transaction,callback);
            calls = 0;
            check(schedule(transaction) == !fail && calls == 1);
            calls = 0;
            check(schedule(new Legacy()) == !fail && calls == 1);
        }
        check(rank(null,null) == 2 && rank(data,data) == 2);
        check(rank(null,data) < 0 && rank(data,null) < 0);
        String prefix = "a".repeat(17000);
        Intent large = new Intent("result").putExtra("payload",prefix + "x");
        Parcel parcel = Parcel.obtain();
        try {
            large.writeToParcel(parcel, 0);
            parcel.setDataPosition(0);
            Intent recreated = Intent.CREATOR.createFromParcel(parcel);
            check(recreated != large && rank(recreated,large) == 1);
        } finally {
            parcel.recycle();
        }
        check(rank(new Intent("result").putExtra("payload",prefix + "y"),large) < 0);
        System.out.println("PASS Framework dispatchActivityResult on final Activity once including throw, empty result isolation, identity, URI parcel round-trip and long shared prefix");
        System.out.println("PASS Framework ClientTransaction, result identity at enqueue, RemoteException and void schedule once");
    }
}

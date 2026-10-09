package org.berberis.jnitest;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import android.widget.TextView;

// Runs the native checks in libjnitest.so (arm64-v8a only) and reports each
// as "JNITEST PASS <name>" / "JNITEST FAIL <name> <detail>" in logcat, then
// "JNITEST DONE <passed>/<total>".
public class MainActivity extends Activity {
  static final String TAG = "JNITEST";

  static { System.loadLibrary("jnitest"); }

  // Implemented in C++; registered in JNI_OnLoad (RegisterNatives) or found
  // by name (Java_ prefix).
  static native int add(int a, int b);
  static native String greet(String name);
  static native double fpMath(double x);
  static native long sumArray(int[] values);
  static native int callBack(MainActivity activity);
  static native String runNativeChecks();
  static native String linkerInfo();
  static native int threadSum(int threads);

  int javaCallback(int x) { return x * 3 + 1; }

  int passed, total;

  void check(String name, boolean ok, String detail) {
    total++;
    if (ok) passed++;
    Log.i(TAG, (ok ? "PASS " : "FAIL ") + name + (ok ? "" : " " + detail));
  }

  @Override
  protected void onCreate(Bundle state) {
    super.onCreate(state);
    StringBuilder out = new StringBuilder();
    try {
      check("add", add(40, 2) == 42, "" + add(40, 2));
      String g = greet("berberis");
      check("greet", "hello, berberis from arm64".equals(g), g);
      double f = fpMath(2.0);
      check("fpMath", Math.abs(f - (Math.sqrt(2.0) * Math.sin(2.0) + Math.exp(0.5))) < 1e-12, "" + f);
      check("sumArray", sumArray(new int[] {1, 2, 3, 4, 5, -100000}) == -99985, "");
      check("callBack", callBack(this) == 22, "" + callBack(this));
      check("threadSum", threadSum(8) == 8 * 1000, "" + threadSum(8));
      String r = runNativeChecks();
      check("nativeChecks", r.isEmpty(), r);
      // Code that introspects the linker must find an AArch64 ELF wherever it
      // looks: dl_iterate_phdr's path, and the linker's path in /proc/self/maps.
      String l = linkerInfo();
      check("linker", !l.contains("x86_64") && !l.contains("errno")
          && l.contains("maps /apex/com.android.runtime/bin/linker64 aarch64"), l);
    } catch (Throwable t) {
      check("exception", false, t.toString());
    }
    String done = "DONE " + passed + "/" + total;
    Log.i(TAG, done);
    out.append(done);
    TextView view = new TextView(this);
    view.setText("Berberis JNI test: " + out);
    setContentView(view);
  }
}

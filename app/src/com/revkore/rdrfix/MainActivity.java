package com.revkore.rdrfix;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.*;
import java.util.*;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

final class BuildConfigLite { static final String VERSION = "1.2"; }

public class MainActivity extends Activity {
    static final String GAME = "com.rockstargames.rdr"; // usual package; others are found by name
    static final String ACTION_STATUS = "com.revkore.rdrfix.INSTALL_STATUS";
    static final int PICK_APKS = 1;

    private TextView logView; private ScrollView scroll; private Button bInstalled, bApks;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private volatile boolean busy;

    @Override protected void onCreate(Bundle s) {
        super.onCreate(s);
        LinearLayout root = new LinearLayout(this); root.setOrientation(LinearLayout.VERTICAL);
        int pad = dp(16); root.setPadding(pad, pad, pad, pad); root.setBackgroundColor(Color.rgb(24, 20, 18));

        TextView title = text("RDR Mali Fix", 22, Color.rgb(200, 40, 30)); title.setTypeface(Typeface.DEFAULT_BOLD);
        TextView sub = text("Исправляет на телефонах с графикой Mali (Exynos, MediaTek, Tensor) в Red Dead Redemption:\n• дыры и крапинки на персонажах, лошадях, повозках и поезде;\n• квадраты лесенкой по краям света ламп и вокруг персонажей.\n\nНе привязан к версии игры: имя библиотеки и пакета берётся из самой сборки. Официальные версии из Google Play и Netflix не трогает.", 14, Color.LTGRAY);
        bInstalled = button("Исправить установленную игру", v -> runPatchInstalled());
        bApks = button("Выбрать файл игры (.apk, .apks, .xapk) и установить с исправлением", v -> pickApks());
        TextView link = text("Patched by t.me/revkore", 14, Color.rgb(90, 160, 230));
        link.setOnClickListener(v -> { try { startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse("https://t.me/revkore"))); } catch (Exception ignored) { } });
        logView = text("", 13, Color.rgb(220, 220, 200)); logView.setTypeface(Typeface.MONOSPACE);
        scroll = new ScrollView(this); scroll.addView(logView);

        root.addView(title); root.addView(sub);
        LinearLayout.LayoutParams bp = new LinearLayout.LayoutParams(-1, -2); bp.setMargins(0, dp(12), 0, 0);
        root.addView(bInstalled, bp);
        LinearLayout.LayoutParams bp2 = new LinearLayout.LayoutParams(-1, -2); bp2.setMargins(0, dp(12), 0, dp(8));
        root.addView(bApks, bp2); root.addView(link);
        root.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1f));
        setContentView(root);
        registerStatus();
        String soc = Build.VERSION.SDK_INT >= 31 ? ", " + Build.SOC_MANUFACTURER + " " + Build.SOC_MODEL : ", " + Build.HARDWARE;
        log("RDR Mali Fix " + BuildConfigLite.VERSION + " · " + Build.MANUFACTURER + " " + Build.MODEL + soc + " · Android " + Build.VERSION.RELEASE + " (API " + Build.VERSION.SDK_INT + ")");
        showState();
    }

    /** Installed packages that look like RDR builds (Rockstar, Netflix or modded package names). */
    private List<ApplicationInfo> games() {
        List<ApplicationInfo> out = new ArrayList<>();
        for (ApplicationInfo ai : getPackageManager().getInstalledApplications(0)) {
            String n = ai.packageName.toLowerCase(Locale.ROOT);
            if (n.equals(GAME) || n.contains("reddead") || n.endsWith(".rdr") || n.contains(".rdr.") || n.contains("rdr1") || n.contains("rdrmobile")) out.add(ai);
        }
        return out;
    }

    private void showState() {
        List<ApplicationInfo> g = games();
        if (g.isEmpty()) { log("Игра не установлена: используйте кнопку с файлом игры."); bInstalled.setEnabled(false); return; }
        for (ApplicationInfo ai : g) {
            try { PackageInfo pi = getPackageManager().getPackageInfo(ai.packageName, 0); log("Установлена игра: " + ai.packageName + " " + pi.versionName); }
            catch (PackageManager.NameNotFoundException ignored) { }
        }
    }

    // ---------------- UI helpers ----------------
    int dp(int v) { return (int) (v * getResources().getDisplayMetrics().density); }
    TextView text(String t, int sp, int color) { TextView v = new TextView(this); v.setText(t); v.setTextSize(sp); v.setTextColor(color); v.setPadding(0, dp(6), 0, dp(6)); return v; }
    Button button(String t, View.OnClickListener l) { Button b = new Button(this); b.setText(t); b.setAllCaps(false); b.setOnClickListener(l); return b; }
    void log(String s) { ui.post(() -> { logView.append(s + "\n"); scroll.post(() -> scroll.fullScroll(View.FOCUS_DOWN)); }); }
    void setBusy(boolean b) { busy = b; ui.post(() -> { bInstalled.setEnabled(!b); bApks.setEnabled(!b); }); }

    private boolean canInstall() {
        if (Build.VERSION.SDK_INT >= 26 && !getPackageManager().canRequestPackageInstalls()) {
            log("Разрешите этому приложению устанавливать приложения и нажмите кнопку ещё раз.");
            startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:" + getPackageName())));
            return false;
        }
        return true;
    }

    private Patcher patcher() throws Exception {
        return new Patcher(asset("librdx.so"), asset("testkey.pk8"), asset("testkey.x509.pem"), this::log);
    }
    private byte[] asset(String n) throws IOException {
        try (InputStream in = getAssets().open(n)) { ByteArrayOutputStream o = new ByteArrayOutputStream(); byte[] b = new byte[65536]; int k; while ((k = in.read(b)) > 0) o.write(b, 0, k); return o.toByteArray(); }
    }

    // ---------------- flow 1: the installed game, only base.apk is replaced ----------------
    private void runPatchInstalled() {
        if (busy || !canInstall()) return;
        List<ApplicationInfo> g = games();
        if (g.isEmpty()) { log("Игра не найдена."); return; }
        if (g.size() == 1) { patchInstalled(g.get(0)); return; }
        String[] names = new String[g.size()]; for (int i = 0; i < names.length; i++) names[i] = g.get(i).packageName;
        new AlertDialog.Builder(this).setTitle("Какую игру исправить?").setItems(names, (d, w) -> patchInstalled(g.get(w))).show();
    }

    private void patchInstalled(ApplicationInfo ai) {
        setBusy(true);
        new Thread(() -> {
            try {
                cleanCache();
                File src = new File(ai.sourceDir); // read in place: base.apk of an installed app is readable, no copy needed
                log("Читаю " + src.getName() + " игры " + ai.packageName + "…");
                int kind = Patcher.signerKind(src, this::log);
                if (kind < 0) { log("Это официальная версия игры. Её подпись и проверку лицензии исправление не трогает, поэтому к ней оно не применяется."); return; }
                if (kind > 0) { log("Сборка подписана ключом её автора, а исправленная будет подписана тестовым ключом Android. Поверх установленной она не встанет. Сохраните прогресс, удалите игру и поставьте её файл (.apk/.apks) кнопкой ниже."); return; }
                if (!enoughSpace(2 * src.length())) return;
                File out = new File(getCacheDir(), "base_fixed.apk");
                patcher().patch(src, new File(getCacheDir(), "work.apk"), out, false);
                PackageInstaller.SessionParams p = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_INHERIT_EXISTING);
                p.setAppPackageName(ai.packageName);
                install(p, s -> writeFile(s, "base.apk", out));
                out.delete();
            } catch (Throwable t) { log("Ошибка: " + t); }
            finally { setBusy(false); }
        }).start();
    }

    // ---------------- flow 2: user's .apks, full install with the patched base ----------------
    private void pickApks() {
        if (busy || !canInstall()) return;
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT); i.addCategory(Intent.CATEGORY_OPENABLE); i.setType("*/*");
        startActivityForResult(i, PICK_APKS);
    }

    static boolean isSplitName(String n) { String l = n.toLowerCase(Locale.ROOT); return l.startsWith("config.") || l.startsWith("split_") || l.contains("/"); }

    @Override protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req != PICK_APKS || res != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData(); setBusy(true);
        new Thread(() -> {
            try {
                cleanCache();
                // what is it: a single APK (has AndroidManifest.xml at the root) or an archive of APKs (.apks/.xapk/.zip)
                boolean single = false; String baseName = null; long baseSize = -1, baseBytes = -1, total = 0; int splits = 0, obb = 0;
                try (ZipInputStream z = new ZipInputStream(new BufferedInputStream(getContentResolver().openInputStream(uri), 1 << 20))) {
                    for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                        String n = e.getName();
                        if (n.equals("AndroidManifest.xml")) { single = true; break; }
                        if (n.toLowerCase(Locale.ROOT).endsWith(".obb")) obb++;
                        if (!n.endsWith(".apk") || n.contains("/")) continue;
                        if (e.getSize() > 0) total += e.getSize();
                        if (n.equals("base.apk")) { baseName = n; baseSize = Long.MAX_VALUE; baseBytes = e.getSize(); }
                        else if (!isSplitName(n)) { long sz = e.getSize() >= 0 ? e.getSize() : 0; if (sz > baseSize) { baseName = n; baseSize = sz; baseBytes = e.getSize(); } }
                        splits++;
                    }
                }
                File base = new File(getCacheDir(), "base_src.apk");
                if (single) { log("Выбран один APK, копирую…"); copy(getContentResolver().openInputStream(uri), base); }
                else {
                    if (baseName == null) { log("В файле не найден основной APK игры. Нужен .apk, .apks или .xapk (архив .zip из частей сначала распакуйте в ZArchiver)."); return; }
                    log("Основной APK в архиве: " + baseName + ", частей всего: " + splits);
                    if (obb > 0) log("В архиве есть .obb: их нужно скопировать в Android/obb вручную, как было в инструкции к сборке.");
                    // peak: the patched base plus the installer's copy of it and of all other parts
                    if (!enoughSpace(total + (baseBytes > 0 ? baseBytes : (1400L << 20)))) return;
                    try (ZipInputStream z = new ZipInputStream(new BufferedInputStream(getContentResolver().openInputStream(uri), 1 << 20))) {
                        for (ZipEntry e; (e = z.getNextEntry()) != null; ) if (e.getName().equals(baseName)) { copyNoClose(z, base); break; }
                    }
                }
                if (!base.exists() || base.length() == 0) { log("Не удалось прочитать основной APK из файла."); return; }
                if (single && !enoughSpace(2 * base.length())) { base.delete(); return; }
                int kind = Patcher.signerKind(base, this::log);
                if (kind < 0) { log("Это официальная версия игры. Её подпись и проверку лицензии исправление не трогает, поэтому к ней оно не применяется."); base.delete(); return; }
                File out = new File(getCacheDir(), "base_fixed.apk");
                Patcher.ManifestInfo mi = patcher().patch(base, new File(getCacheDir(), "work.apk"), out, true); base.delete();
                if (mi.pkg == null) { log("В манифесте не найдено имя пакета."); return; }
                try { getPackageManager().getPackageInfo(mi.pkg, 0); log("Эта игра уже установлена. Если установка откажет из-за подписи, удалите игру (сначала сохраните прогресс) и повторите."); }
                catch (PackageManager.NameNotFoundException ignored) { }
                PackageInstaller.SessionParams p = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
                p.setAppPackageName(mi.pkg);
                final String bn = baseName; final boolean one = single;
                install(p, s -> {
                    writeFile(s, "base.apk", out);
                    if (one) return;
                    try (ZipInputStream z = new ZipInputStream(new BufferedInputStream(getContentResolver().openInputStream(uri), 1 << 20))) {
                        for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                            String n = e.getName();
                            if (n.equals(bn) || !n.endsWith(".apk") || n.contains("/")) continue;
                            log("Копирую " + n + "…");
                            try (OutputStream o = s.openWrite(n, 0, e.getSize())) { copyStream(z, o); s.fsync(o); }
                        }
                    }
                });
                out.delete();
            } catch (Throwable t) { log("Ошибка: " + t); }
            finally { setBusy(false); }
        }).start();
    }

    /** Removes leftovers of an earlier failed run. */
    void cleanCache() { for (String n : new String[] { "base_src.apk", "work.apk", "base_fixed.apk" }) new File(getCacheDir(), n).delete(); }

    /** Checks free space on the phone's internal storage (cache and the installer both live there). */
    boolean enoughSpace(long need) {
        long free = getCacheDir().getUsableSpace(), want = need + (500L << 20);
        if (free >= want) return true;
        log(String.format(Locale.ROOT, "Мало места в памяти телефона: свободно %.1f ГБ, нужно около %.1f ГБ. Освободите место и повторите.", free / 1073741824.0, want / 1073741824.0));
        return false;
    }

    // ---------------- install ----------------
    interface Writer { void write(PackageInstaller.Session s) throws IOException; }

    private void install(PackageInstaller.SessionParams p, Writer w) throws IOException {
        PackageInstaller pi = getPackageManager().getPackageInstaller();
        int id = pi.createSession(p);
        try (PackageInstaller.Session s = pi.openSession(id)) {
            w.write(s);
            log("Запускаю установку. Подтвердите обновление игры в системном окне.");
            Intent i = new Intent(ACTION_STATUS).setPackage(getPackageName());
            int fl = PendingIntent.FLAG_UPDATE_CURRENT | (Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0);
            s.commit(PendingIntent.getBroadcast(this, id, i, fl).getIntentSender());
        }
    }

    private void writeFile(PackageInstaller.Session s, String name, File f) throws IOException {
        try (InputStream in = new FileInputStream(f); OutputStream o = s.openWrite(name, 0, f.length())) { copyStream(in, o); s.fsync(o); }
    }

    private final BroadcastReceiver status = new BroadcastReceiver() {
        @Override public void onReceive(Context c, Intent i) {
            int st = i.getIntExtra(PackageInstaller.EXTRA_STATUS, -999);
            if (st == PackageInstaller.STATUS_PENDING_USER_ACTION) {
                Intent confirm = i.getParcelableExtra(Intent.EXTRA_INTENT);
                if (confirm != null) { confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK); startActivity(confirm); }
            } else if (st == PackageInstaller.STATUS_SUCCESS) {
                log("Готово. Запустите игру: при старте появится надпись «Patched by t.me/revkore».");
            } else {
                String m = i.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE);
                log("Установка не удалась (" + st + "): " + m);
                if (st == PackageInstaller.STATUS_FAILURE_CONFLICT || (m != null && m.contains("signatures do not match"))) log("Установленная игра подписана другим ключом. Сохраните прогресс, удалите её и поставьте файл игры через это приложение.");
            }
        }
    };

    private void registerStatus() {
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(status, new IntentFilter(ACTION_STATUS), Context.RECEIVER_NOT_EXPORTED);
        else registerReceiver(status, new IntentFilter(ACTION_STATUS));
    }
    @Override protected void onDestroy() { try { unregisterReceiver(status); } catch (Exception ignored) { } super.onDestroy(); }

    // ---------------- io ----------------
    static void copyStream(InputStream in, OutputStream o) throws IOException { byte[] b = new byte[1 << 20]; int k; while ((k = in.read(b)) > 0) o.write(b, 0, k); }
    static void copy(InputStream in, File f) throws IOException { try (InputStream i = in; OutputStream o = new FileOutputStream(f)) { copyStream(i, o); } }
    static void copyNoClose(InputStream in, File f) throws IOException { try (OutputStream o = new FileOutputStream(f)) { copyStream(in, o); } }
}

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 SpektraLens contributors. See NOTICE for upstream attribution.
package app.spektrafilm;

import android.app.*;
import android.content.*;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.PackageInstaller;
import android.net.ConnectivityManager;
import android.net.Uri;
import android.os.Build;
import android.provider.Settings;
import android.util.Log;
import android.widget.*;
import java.io.*;
import java.net.*;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.*;
import java.util.concurrent.atomic.AtomicBoolean;

/** Only update metadata and APK bytes cross the network; no photo or device data is read. */
final class UpdateController {
  static final String MANIFEST = "https://github.com/softworker163/SpektraLens/releases/latest/download/latest.json";
  static final String RELEASES = "https://github.com/softworker163/SpektraLens/releases/latest";
  static final String EXTRA_STARTING_VERSION_CODE = "spektra.starting_version_code";
  static final String EXTRA_TARGET_VERSION_CODE = "spektra.target_version_code";
  private final Activity activity;
  private final ExecutorService worker = Executors.newSingleThreadExecutor();
  private final AtomicBoolean cancelled = new AtomicBoolean();
  private volatile HttpURLConnection connection;
  private boolean busy, closed;
  private boolean checking, manualCheck;
  private File updateFile;
  private AlertDialog progress;
  private AlertDialog activeDialog;
  private UpdateNotesDialog notice;
  private final String version;
  private final long code;
  private final SharedPreferences noticeCache;
  private final UpdateAvailability availability;
  private Runnable availabilityChanged;

  UpdateController(Activity activity) {
    this.activity = activity;
    updateFile = new File(activity.getCacheDir(), "updates/" + java.util.UUID.randomUUID() + ".apk");
    try {
      android.content.pm.PackageInfo info = activity.getPackageManager().getPackageInfo(activity.getPackageName(), 0);
      version = info.versionName; code = info.getLongVersionCode();
    } catch (Exception e) { throw new IllegalStateException(e); }
    noticeCache = activity.getSharedPreferences("update_notice", Context.MODE_PRIVATE);
    availability =
        new UpdateAvailability(code, Build.VERSION.SDK_INT, noticeCache.getString("manifest", null));
    persistAvailability();
    cleanStaleUpdateApks();
  }

  private void cleanStaleUpdateApks() {
    String keepPending = pending().getString("file", null);
    String keepCurrent = updateFile.getName();
    File dir = updateFile.getParentFile();
    if (dir == null) return;
    worker.execute(
        () -> {
          File[] files = dir.listFiles((d, name) -> name.endsWith(".apk"));
          if (files == null) return;
          for (File f : files) {
            if (!f.getName().equals(keepPending) && !f.getName().equals(keepCurrent)) f.delete();
          }
        });
  }

  private void showDialog(AlertDialog dialog) {
    if (closed || activity.isFinishing() || activity.isDestroyed()) return;
    if (activeDialog != null && activeDialog.isShowing()) activeDialog.dismiss();
    activeDialog = dialog;
    dialog.setOnDismissListener(
        d -> {
          if (activeDialog == dialog) activeDialog = null;
        });
    dialog.show();
  }

  boolean hasAvailableUpdate() { return availability.available() != null; }

  void setAvailabilityListener(Runnable listener) {
    availabilityChanged = listener;
    if (listener != null) listener.run();
  }

  /** Called when the app becomes visible. Never opens a window or starts an APK download. */
  void checkInBackground() {
    // Returning from unknown-source settings must let resume() finish the pending install first.
    if (busy || closed || pending().contains("sha256") || notice != null && notice.isShowing()) return;
    startCheck(false);
  }

  void check() {
    if (closed || notice != null && notice.isShowing()) return;
    if (checking && !cancelled.get()) {
      // A tap during startup joins the in-flight request instead of opening a second connection.
      manualCheck = true;
      showCheckProgress();
      return;
    }
    if (busy) return;
    startCheck(true);
  }

  private void showCheckProgress() {
    if (progress != null) return;
    progress = new Haptics.DialogBuilder(activity).setTitle("检查更新")
        .setMessage("正在检查新版本…").setNegativeButton("取消", (d, n) -> cancel()).create();
    progress.setOnCancelListener(d -> cancel()); progress.show();
  }

  private void startCheck(boolean manual) {
    busy = true; checking = true; manualCheck = manual; cancelled.set(false);
    if (manual) showCheckProgress();
    worker.execute(() -> {
      try {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        transfer(MANIFEST, bytes, 65536, null);
        String json = bytes.toString(StandardCharsets.UTF_8.name());
        UpdateManifest manifest = UpdateManifest.parse(json);
        post(() -> {
          availability.accept(manifest, json);
          persistAvailability();
          if (availabilityChanged != null) availabilityChanged.run();
          boolean showResult = manualCheck;
          finishProgress();
          if (!showResult) return;
          if (!manifest.isNewerThan(code)) { message("已是最新版本", "当前版本为 " + version + "。"); return; }
          if (Build.VERSION.SDK_INT < manifest.minSdk) {
            message("暂时无法更新", "新版本需要 Android API " + manifest.minSdk + " 或更高版本。"); return;
          }
          notice = new UpdateNotesDialog(activity, version, manifest, () -> download(manifest));
          notice.setOnDismissListener(dialog -> notice = null);
          notice.show();
        });
      } catch (Exception e) {
        Log.w("SpektraUpdate", "未能获取版本信息", e);
        post(() -> {
          boolean showError = manualCheck;
          finishProgress();
          // Preserve last confirmed metadata on network/parse failures; no background popups.
          if (showError) message("暂时无法检查更新",
              "未能获取版本信息。可能是网络不可用，或发布页尚未提供更新清单；可稍后重试，或打开发布页查看。");
        });
      }
    });
  }

  private void persistAvailability() {
    if (availability.cachedJson() == null) noticeCache.edit().remove("manifest").apply();
    else noticeCache.edit().putString("manifest", availability.cachedJson()).apply();
  }

  private void download(UpdateManifest manifest) {
    if (busy || closed) return;
    if (wifiOnly() && !onWifi()) {
      showDialog(
          new Haptics.DialogBuilder(activity)
              .setTitle("需要 Wi-Fi")
              .setMessage("已开启「仅 Wi-Fi 下载更新」。连接 Wi-Fi 后重试，或在设置中关闭这个开关。")
              .setPositiveButton("知道了", null)
              .create());
      return;
    }
    busy = true; cancelled.set(false);
    LinearLayout content = new LinearLayout(activity); content.setOrientation(LinearLayout.VERTICAL);
    int pad = (int) (24 * activity.getResources().getDisplayMetrics().density);
    content.setPadding(pad, pad, pad, pad);
    ProgressBar bar = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
    bar.setMax(100); bar.setIndeterminate(manifest.sizeBytes == UpdateManifest.MAX_APK_BYTES);
    TextView label = new TextView(activity); label.setText("正在下载…");
    AppStyle.setTypeface(label, AppStyle.FONT_REGULAR);
    content.addView(label); content.addView(bar);
    progress = new Haptics.DialogBuilder(activity).setTitle("下载更新 " + manifest.versionName)
        .setView(content).setNegativeButton("取消", (d, n) -> cancel()).create();
    progress.setOnCancelListener(d -> cancel()); progress.show();
    worker.execute(() -> {
      File file = apk();
      try {
        File directory = file.getParentFile();
        if (!directory.isDirectory() && !directory.mkdirs()) throw new IOException("cache directory");
        Exception last = null;
        boolean verified = false;
        for (String url : manifest.urls) {
          if (cancelled.get()) throw new InterruptedIOException();
          try {
            try (OutputStream out = new FileOutputStream(file)) {
              transfer(url, out, manifest.sizeBytes, count -> post(() -> {
                bar.setProgress((int) (count * 100 / manifest.sizeBytes));
                label.setText(String.format(java.util.Locale.ROOT, "已下载 %.1f MB", count / 1048576.0));
              }));
            }
            if (!UpdateManifest.verify(file, manifest.sha256)) throw new IOException("SHA-256 mismatch");
            verified = true; break;
          } catch (Exception e) { file.delete(); last = e; }
        }
        if (!verified) throw new IOException("all download sources failed", last);
        if (cancelled.get()) throw new InterruptedIOException();
        post(() -> { finishProgress(); requestInstall(manifest.sha256); });
      } catch (Exception e) { file.delete(); fail("更新未完成", "下载或校验失败，更新包已删除。请稍后重试。", e); }
    });
  }

  private interface Progress { void bytes(long count); }
  private void transfer(String address, OutputStream out, long limit, Progress progress) throws IOException {
    String next = address;
    for (int redirects = 0; redirects <= 5; redirects++) {
      UpdateManifest.https(next);
      HttpURLConnection http = (HttpURLConnection) new URL(next).openConnection();
      connection = http;
      try {
        http.setInstanceFollowRedirects(false); http.setConnectTimeout(15000); http.setReadTimeout(20000);
        http.setRequestProperty("User-Agent", "SpektraLens/" + version);
        http.setRequestProperty("Accept-Encoding", "identity");
        if (cancelled.get()) throw new InterruptedIOException();
        int status = http.getResponseCode();
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
          String location = http.getHeaderField("Location");
          if (location == null) throw new IOException("missing redirect");
          next = new URL(new URL(next), location).toString(); continue;
        }
        if (status != 200 || http.getContentLengthLong() > limit) throw new IOException("HTTP status or size: " + status);
        try (InputStream in = http.getInputStream()) {
          byte[] buffer = new byte[32768]; long total = 0, notified = 0; int n;
          while ((n = in.read(buffer)) != -1) {
            if (cancelled.get() || Thread.currentThread().isInterrupted()) throw new InterruptedIOException();
            total += n; if (total > limit) throw new IOException("size limit");
            out.write(buffer, 0, n);
            if (progress != null && total - notified >= 131072) { progress.bytes(total); notified = total; }
          }
          if (http.getContentLengthLong() >= 0 && total != http.getContentLengthLong()) throw new IOException("truncated download");
          if (progress != null) progress.bytes(total);
        }
        return;
      } finally { http.disconnect(); connection = null; }
    }
    throw new IOException("redirect limit");
  }

  private File apk() { return updateFile; }
  private SharedPreferences pending() { return activity.getSharedPreferences("pending_update", Context.MODE_PRIVATE); }
  private void requestInstall(String hash) {
    if (!activity.getPackageManager().canRequestPackageInstalls()) {
      AlertDialog dialog =
          new Haptics.DialogBuilder(activity)
              .setTitle("允许安装更新")
              .setMessage("请在系统设置中允许 SpektraLens 安装未知应用，返回后继续安装。")
              .setNegativeButton("稍后", (d, n) -> apk().delete())
              .setPositiveButton(
                  "前往设置",
                  (d, n) -> {
                    pending().edit().putString("sha256", hash).putString("file", apk().getName()).apply();
                    try {
                      activity.startActivity(
                          new Intent(
                              Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                              Uri.parse("package:" + activity.getPackageName())));
                    } catch (Exception e) {
                      pending().edit().clear().apply();
                      fail("更新未完成", "无法打开安装授权设置。", e);
                    }
                  })
              .create();
      dialog.setOnCancelListener(d -> apk().delete());
      showDialog(dialog);
    } else install(hash);
  }

  void resume() {
    String hash = pending().getString("sha256", null);
    if (hash == null) return;
    String name = pending().getString("file", "");
    pending().edit().clear().apply();
    if (!name.matches("[0-9a-f-]{36}\\.apk")) return;
    updateFile = new File(activity.getCacheDir(), "updates/" + name);
    if (activity.getPackageManager().canRequestPackageInstalls()) { install(hash); return; }
    // Retry reuses the verified package instead of asking for another 22 MB download;
    // declining removes it so no unreferenced APK is left behind in the cache.
    AlertDialog dialog =
        new Haptics.DialogBuilder(activity)
            .setTitle("尚未允许安装")
            .setMessage("需要允许 SpektraLens 安装应用，才能继续安装已下载的更新。")
            .setNegativeButton("稍后", (d, n) -> apk().delete())
            .setPositiveButton("重试", (d, n) -> requestInstall(hash))
            .create();
    dialog.setOnCancelListener(d -> apk().delete());
    showDialog(dialog);
  }

  private void install(String hash) {
    if (busy || closed) return;
    busy = true; cancelled.set(false);
    worker.execute(() -> {
      PackageInstaller installer = activity.getPackageManager().getPackageInstaller();
      int id = -1;
      try {
        if (!UpdateManifest.verify(apk(), hash)) throw new IOException("SHA-256 mismatch before install");
        PackageInstaller.SessionParams params = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        params.setAppPackageName(activity.getPackageName());
        params.setSize(apk().length());
        if (Build.VERSION.SDK_INT >= 31) params.setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_REQUIRED);
        id = installer.createSession(params);
        try (PackageInstaller.Session session = installer.openSession(id)) {
          try (InputStream in = new FileInputStream(apk()); OutputStream out = session.openWrite("base.apk", 0, apk().length())) {
            byte[] buffer = new byte[32768]; int n;
            while ((n = in.read(buffer)) != -1) {
              if (cancelled.get()) throw new InterruptedIOException();
              out.write(buffer, 0, n);
            }
            session.fsync(out);
          }
          Intent callback = new Intent(activity, UpdateInstallActivity.class);
          PackageManager packages = activity.getPackageManager();
          PackageInfo candidate =
              Build.VERSION.SDK_INT >= 33
                  ? packages.getPackageArchiveInfo(
                      apk().getAbsolutePath(), PackageManager.PackageInfoFlags.of(0))
                  : packages.getPackageArchiveInfo(apk().getAbsolutePath(), 0);
          if (candidate != null) {
            callback
                .putExtra(EXTRA_STARTING_VERSION_CODE, code)
                .putExtra(EXTRA_TARGET_VERSION_CODE, candidate.getLongVersionCode());
          }
          int flags = PendingIntent.FLAG_UPDATE_CURRENT;
          if (Build.VERSION.SDK_INT >= 31) flags |= PendingIntent.FLAG_MUTABLE;
          android.os.Bundle callbackOptions = null;
          if (Build.VERSION.SDK_INT >= 35) {
            // Android 15 requires the creator to opt in before the installer can open this
            // private status Activity and present STATUS_PENDING_USER_ACTION.
            ActivityOptions options = ActivityOptions.makeBasic();
            options.setPendingIntentCreatorBackgroundActivityStartMode(
                ActivityOptions.MODE_BACKGROUND_ACTIVITY_START_ALLOWED);
            callbackOptions = options.toBundle();
          }
          PendingIntent result = PendingIntent.getActivity(activity, id, callback, flags, callbackOptions);
          if (cancelled.get()) throw new InterruptedIOException();
          session.commit(result.getIntentSender());
        }
        apk().delete(); post(() -> busy = false);
      } catch (Exception e) {
        if (id >= 0) { try { installer.abandonSession(id); } catch (Exception ignored) { } }
        apk().delete(); fail("更新未完成", "无法安装更新，请确认安装包与当前应用使用相同签名。", e);
      }
    });
  }

  private boolean wifiOnly() {
    return activity.getSharedPreferences("darkroom", Context.MODE_PRIVATE)
        .getBoolean("wifi_only_updates", true);
  }

  private boolean onWifi() {
    ConnectivityManager manager =
        (ConnectivityManager) activity.getSystemService(Context.CONNECTIVITY_SERVICE);
    if (manager == null) return false;
    // "Only on Wi-Fi" exists to avoid mobile data. Treat any non-metered network as
    // allowed so Wi-Fi behind a VPN or a wired network is not blocked by mistake.
    return !manager.isActiveNetworkMetered();
  }

  private void message(String title, String text) {
    showDialog(
        new Haptics.DialogBuilder(activity)
            .setTitle(title)
            .setMessage(text)
            .setPositiveButton("完成", null)
            .setNeutralButton("打开发布页", (d, n) -> openReleases(activity))
            .create());
  }
  static void openReleases(Activity activity) {
    try { activity.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(RELEASES))); }
    catch (Exception e) { AppNotice.show(activity, "未找到可打开网页的应用"); }
  }
  private void post(Runnable action) { activity.runOnUiThread(() -> { if (!closed && !activity.isFinishing() && !activity.isDestroyed() && !cancelled.get()) action.run(); }); }
  private void fail(String title, String text, Exception e) {
    Log.w("SpektraUpdate", title + "：" + text, e);
    post(() -> { finishProgress(); message(title, text); });
  }
  private void finishProgress() {
    busy = false; checking = false; manualCheck = false;
    if (progress != null) { progress.dismiss(); progress = null; }
  }
  private void cancel() {
    if (closed || cancelled.getAndSet(true)) return;
    HttpURLConnection http = connection;
    if (http != null) workerDisconnect(http);
    // Keep the operation busy until its worker has unwound; a new operation cannot reuse its file.
    worker.execute(() -> { apk().delete(); activity.runOnUiThread(this::finishProgress); });
  }
  private void workerDisconnect(HttpURLConnection http) { new Thread(http::disconnect, "update-cancel").start(); }
  void close() {
    if (closed) return;
    closed = true; cancelled.set(true);
    availabilityChanged = null;
    if (connection != null) workerDisconnect(connection);
    if (progress != null) { progress.dismiss(); progress = null; }
    if (activeDialog != null) { activeDialog.dismiss(); activeDialog = null; }
    if (notice != null) { notice.dismiss(); notice = null; }
    File cacheFile = apk();
    boolean preserve = cacheFile.getName().equals(pending().getString("file", null));
    worker.execute(() -> { if (!preserve) cacheFile.delete(); });
    worker.shutdown();
  }
}

package com.example.kyrospades;

import org.libsdl.app.SDLActivity;

import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.provider.Settings;
import android.view.View;
import android.widget.Toast;
import androidx.core.content.FileProvider;

import java.io.File;

public class KyroSpadesActivity extends SDLActivity {
    // SDL2 is statically linked into libmain.so — don't try to load libSDL2.so separately
    @Override
    protected String[] getLibraries() {
        return new String[] { "main" };
    }

    /* Called from native (window.c) via JNI when the in-game Fullscreen toggle
       changes. Hides only the top status bar and leaves the bottom navigation
       bar visible, unlike SDL's built-in fullscreen which hides both and leaves
       the player with no back button to exit the menu. Must run on the UI
       thread: system-UI changes from the SDL thread are illegal. */
    public static void setStatusBarHidden(final boolean hidden) {
        final SDLActivity activity = mSingleton;
        if (activity == null)
            return;
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                int flags = hidden
                    ? (View.SYSTEM_UI_FLAG_FULLSCREEN
                       | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                       | View.SYSTEM_UI_FLAG_LAYOUT_STABLE)
                    : (View.SYSTEM_UI_FLAG_VISIBLE
                       | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
                activity.getWindow().getDecorView().setSystemUiVisibility(flags);
            }
        });
    }

    /* Called from native (window.c) when the user taps Share on a demo. `path`
       is relative to the app's external files dir (the CWD the native side
       chdir()s into), e.g. "demos/foo.demo". Resolves it to an absolute file,
       wraps it in a FileProvider content URI, and fires an ACTION_SEND chooser.
       Runs on the UI thread because it starts an activity. */
    public static void shareFile(final String path) {
        final SDLActivity activity = mSingleton;
        if (activity == null || path == null)
            return;
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                try {
                    File file = new File(activity.getExternalFilesDir(null), path);
                    if (!file.exists())
                        return;
                    Uri uri = FileProvider.getUriForFile(
                        activity, activity.getPackageName() + ".fileprovider", file);
                    Intent intent = new Intent(Intent.ACTION_SEND);
                    intent.setType("application/octet-stream");
                    intent.putExtra(Intent.EXTRA_STREAM, uri);
                    intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    activity.startActivity(
                        Intent.createChooser(intent, "Share demo").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
                } catch (Exception e) {
                    /* Bad provider config or no app to receive — nothing to do. */
                }
            }
        });
    }

    /* Called from native (window.c) when the in-game updater downloaded a new
       build. `path` is relative to the app's external files dir (the CWD the
       native side chdir()s into), e.g. "cache/update/KyroSpades.apk".

       The APK is handed to the system installer as a FileProvider content URI:
       since Android 7 the installer rejects file:// URIs. The user has to
       confirm the installation, and the system refuses the update when the
       new APK is signed with a different key or has a lower version code.

       The "install unknown apps" permission has to be granted by the user
       first. When it is missing, the per-app settings screen is opened
       instead and the user has to come back and tap update again. */
    public static void installApk(final String path) {
        final SDLActivity activity = mSingleton;
        if (activity == null || path == null)
            return;
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                try {
                    File file = new File(activity.getExternalFilesDir(null), path);
                    if (!file.exists()) {
                        toast(activity, "The downloaded update is missing.");
                        openReleasePage(activity);
                        return;
                    }
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                            && !activity.getPackageManager().canRequestPackageInstalls()) {
                        Intent settings = new Intent(
                            Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                            Uri.parse("package:" + activity.getPackageName()));
                        activity.startActivity(settings);
                        toast(activity, "Allow KyroSpades to install apps, then tap update again.");
                        return;
                    }
                    Uri uri = FileProvider.getUriForFile(
                        activity, activity.getPackageName() + ".fileprovider", file);
                    Intent intent = new Intent(Intent.ACTION_VIEW);
                    intent.setDataAndType(uri, "application/vnd.android.package-archive");
                    intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    activity.startActivity(intent);
                } catch (Exception e) {
                    /* No installer, or the provider is misconfigured. The
                       release page is the way out. */
                    toast(activity, "The system installer could not be opened.");
                    openReleasePage(activity);
                }
            }
        });
    }

    /* Shows a short message to the user. */
    private static void toast(final SDLActivity activity, final String text) {
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                Toast.makeText(activity, text, Toast.LENGTH_LONG).show();
            }
        });
    }

    /* Opens the page of the published release, so that the user can get
       the new build there when the app cannot install it by itself. */
    private static void openReleasePage(final SDLActivity activity) {
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                try {
                    Intent page = new Intent(Intent.ACTION_VIEW,
                        Uri.parse("https://github.com/Kyrope01/KyroSpades/releases/tag/release"));
                    activity.startActivity(page);
                } catch (Exception ignored) {
                    /* No browser either. */
                }
            }
        });
    }
}

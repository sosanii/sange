package org.scrip.app;

import android.content.Context;
import android.content.Intent;
import android.content.ClipData;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import java.util.Arrays;
import java.util.HashSet;
import android.net.Uri;
import android.util.Log;
import android.os.Build;
import android.provider.Settings;
import androidx.core.content.FileProvider;
import java.io.File;

public final class ApkInstaller {
    public static final int FAILED = 0;
    public static final int PERMISSION_REQUIRED = 1;
    public static final int INSTALLER_OPENED = 2;
    public static final int INCOMPATIBLE_APK = 3;
    private ApkInstaller() {}

    public static int install(Context context, String path) {
        try {
            File apk = new File(path);
            if (!apk.isFile() || apk.length() == 0) return FAILED;
            PackageManager manager = context.getPackageManager();
            int flags = Build.VERSION.SDK_INT >= 28 ? PackageManager.GET_SIGNING_CERTIFICATES
                                                   : PackageManager.GET_SIGNATURES;
            PackageInfo installed = manager.getPackageInfo(context.getPackageName(), flags);
            PackageInfo candidate = manager.getPackageArchiveInfo(path, flags);
            if (candidate == null || !"org.scrip.app".equals(candidate.packageName)
                || !context.getPackageName().equals(candidate.packageName)
                || versionCode(candidate) <= versionCode(installed)
                || !sameSigners(installed, candidate)) return INCOMPATIBLE_APK;
            if (Build.VERSION.SDK_INT >= 26 && !context.getPackageManager().canRequestPackageInstalls()) {
                Intent permission = new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                    Uri.parse("package:" + context.getPackageName()));
                permission.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                context.startActivity(permission);
                return PERMISSION_REQUIRED;
            }
            Uri uri = FileProvider.getUriForFile(context, context.getPackageName() + ".qtprovider", apk);
            Intent intent = new Intent(Intent.ACTION_VIEW);
            intent.setDataAndType(uri, "application/vnd.android.package-archive");
            intent.setClipData(ClipData.newRawUri("SCrip update", uri));
            intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_ACTIVITY_NEW_TASK);
            context.startActivity(intent);
            return INSTALLER_OPENED;
        } catch (RuntimeException | PackageManager.NameNotFoundException error) {
            Log.e("SCrip", "Не удалось открыть установщик APK", error);
            return FAILED;
        }
    }

    private static long versionCode(PackageInfo info) {
        return Build.VERSION.SDK_INT >= 28 ? info.getLongVersionCode() : info.versionCode;
    }

    private static boolean sameSigners(PackageInfo installed, PackageInfo candidate) {
        Signature[] current = installed.signatures;
        Signature[] next = candidate.signatures;
        if (Build.VERSION.SDK_INT >= 28) {
            if (installed.signingInfo == null || candidate.signingInfo == null) return false;
            current = installed.signingInfo.getApkContentsSigners();
            next = candidate.signingInfo.getApkContentsSigners();
        }
        return current != null && next != null && current.length > 0
            && new HashSet<>(Arrays.asList(current)).equals(new HashSet<>(Arrays.asList(next)));
    }
}

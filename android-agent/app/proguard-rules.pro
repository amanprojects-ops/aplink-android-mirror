# Keep Shizuku IPC and OkHttp classes intact when minifying
-keep class rikka.shizuku.** { *; }
-dontwarn okhttp3.**
-dontwarn okio.**

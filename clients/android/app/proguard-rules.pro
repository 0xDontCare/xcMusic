# Keep Media3 / OkHttp / CameraX reflective internals clean under R8
-dontwarn okhttp3.**
-dontwarn okio.**
-dontwarn javax.annotation.**
-dontwarn org.conscrypt.**
-dontwarn org.bouncycastle.**
-dontwarn org.openjsse.**

-keep class com.xcmusic.companion.data.** { *; }

import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

// Read standalone Android Companion version & targeted Radio API version from version.properties
val companionProps = Properties().apply {
    val vf = rootProject.file("version.properties")
    if (vf.isFile) vf.inputStream().use { load(it) }
}
val parsedVersionName: String = companionProps.getProperty("COMPANION_VERSION_NAME", "1.0.0").trim()
val parsedVersionCode: Int = companionProps.getProperty("COMPANION_VERSION_CODE", "10000").trim().toIntOrNull() ?: 10000
val targetApiVersion: String = companionProps.getProperty("TARGET_API_VERSION", "1.1").trim()
val targetApiMajor: Int = companionProps.getProperty("TARGET_API_MAJOR", "1").trim().toIntOrNull() ?: 1
val targetApiMinor: Int = companionProps.getProperty("TARGET_API_MINOR", "1").trim().toIntOrNull() ?: 1

// Optional release signing from environment variables or local gitignored signing.properties
val signingProps = Properties().apply {
    val f = rootProject.file("signing.properties")
    if (f.isFile) f.inputStream().use { load(it) }
}
val ksPath = System.getenv("XCMUSIC_ANDROID_KEYSTORE")
    ?: signingProps.getProperty("storeFile")
val ksPass = System.getenv("XCMUSIC_ANDROID_STORE_PASS")
    ?: signingProps.getProperty("storePassword")
val ksAlias = System.getenv("XCMUSIC_ANDROID_KEY_ALIAS")
    ?: signingProps.getProperty("keyAlias")
val ksKeyPass = System.getenv("XCMUSIC_ANDROID_KEY_PASS")
    ?: signingProps.getProperty("keyPassword")
    ?: ksPass
val hasReleaseSigning = !ksPath.isNullOrBlank() &&
    !ksPass.isNullOrBlank() &&
    !ksAlias.isNullOrBlank() &&
    file(ksPath).isFile

android {
    namespace = "com.xcmusic.companion"
    compileSdk = 35

    defaultConfig {
        applicationId = "com.xcmusic.companion"
        minSdk = 26
        targetSdk = 35
        versionCode = parsedVersionCode
        versionName = parsedVersionName

        buildConfigField("String", "TARGET_API_VERSION", "\"$targetApiVersion\"")
        buildConfigField("int", "TARGET_API_MAJOR", "$targetApiMajor")
        buildConfigField("int", "TARGET_API_MINOR", "$targetApiMinor")

        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
        vectorDrawables {
            useSupportLibrary = true
        }
    }

    signingConfigs {
        if (hasReleaseSigning) {
            create("release") {
                storeFile = file(ksPath!!)
                storePassword = ksPass
                keyAlias = ksAlias
                keyPassword = ksKeyPass
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro"
            )
            if (hasReleaseSigning) {
                signingConfig = signingConfigs.getByName("release")
            }
        }
        debug {
            applicationIdSuffix = ".debug"
            versionNameSuffix = "-debug"
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
    buildFeatures {
        compose = true
        buildConfig = true
    }
    packaging {
        resources {
            excludes += "/META-INF/{AL2.0,LGPL2.1}"
        }
    }
    testOptions {
        unitTests.isReturnDefaultValues = true
    }
}

dependencies {
    val composeBom = platform("androidx.compose:compose-bom:2024.12.01")
    implementation(composeBom)

    implementation("androidx.core:core-ktx:1.15.0")
    implementation("androidx.lifecycle:lifecycle-runtime-ktx:2.8.7")
    implementation("androidx.lifecycle:lifecycle-runtime-compose:2.8.7")
    implementation("androidx.lifecycle:lifecycle-viewmodel-compose:2.8.7")
    implementation("androidx.activity:activity-compose:1.9.3")

    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.ui:ui-graphics")
    implementation("androidx.compose.ui:ui-tooling-preview")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.material:material-icons-extended")

    // Media3 / ExoPlayer + OkHttp DataSource (supports custom TLS cert pinning on live Ogg/Opus)
    implementation("androidx.media3:media3-exoplayer:1.5.1")
    implementation("androidx.media3:media3-session:1.5.1")
    implementation("androidx.media3:media3-datasource-okhttp:1.5.1")

    // OkHttp HTTP/HTTPS + SSE live event stream client (zero Play Services)
    implementation("com.squareup.okhttp3:okhttp:4.12.0")
    implementation("com.squareup.okhttp3:okhttp-sse:4.12.0")

    // 100% FOSS CameraX + ZXing QR Code scanner (zero Google Play Services / ML Kit)
    implementation("androidx.camera:camera-core:1.4.1")
    implementation("androidx.camera:camera-camera2:1.4.1")
    implementation("androidx.camera:camera-lifecycle:1.4.1")
    implementation("androidx.camera:camera-view:1.4.1")
    implementation("com.google.zxing:core:3.5.3")

    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.9.0")

    // JVM Unit Tests (no Robolectric or emulator required)
    testImplementation("junit:junit:4.13.2")
    testImplementation("com.squareup.okhttp3:mockwebserver:4.12.0")
    testImplementation("org.json:json:20240303")
    testImplementation("org.jetbrains.kotlinx:kotlinx-coroutines-test:1.9.0")

    debugImplementation("androidx.compose.ui:ui-tooling")
}

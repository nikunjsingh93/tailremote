plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

val hostVersion = "2.4.0"

android {
    namespace = "io.github.nikunjsingh93.tailremote"
    compileSdk = 36
    ndkVersion = "28.2.13676358"

    defaultConfig {
        applicationId = "io.github.nikunjsingh93.tailremote"
        minSdk = 26 // the first Android that can hold a finger down across several gestures
        targetSdk = 36
        versionCode = 3
        versionName = "$hostVersion-3"
        ndk { abiFilters += listOf("arm64-v8a", "armeabi-v7a") }
        externalNativeBuild { cmake { arguments += "-DTAILREMOTE_VERSION=$hostVersion" } }
    }
    externalNativeBuild { cmake { path = file("src/main/cpp/CMakeLists.txt"); version = "3.31.6" } }
    buildTypes {
        release {
            // Signed with this computer's debug key: fine for installing on your own phones.
            signingConfig = signingConfigs.getByName("debug")
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    lint { checkReleaseBuilds = false }
}

// The web page the phone serves is the same one the other hosts use.
val webAssets = tasks.register<Sync>("webAssets") {
    from(rootProject.file("../web")) { into("web") }
    into(layout.buildDirectory.dir("webAssets"))
}
android.sourceSets["main"].assets.srcDir(layout.buildDirectory.dir("webAssets"))
tasks.named("preBuild") { dependsOn(webAssets) }

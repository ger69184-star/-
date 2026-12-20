plugins {
    id("com.android.library")
}

android {
    namespace = "com.example.overlaypanel.memhook"
    compileSdk = 34

    defaultConfig {
        minSdk = 29

        // Inline-хуки реализованы для arm64-v8a и x86_64; на armeabi-v7a
        // find/read/write работают, installHook вернёт ошибку.
        ndk {
            abiFilters += listOf("arm64-v8a", "armeabi-v7a", "x86_64")
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro"
            )
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }
}

// Зависимостей нет: только android.util.Log + JNI.
dependencies {
}

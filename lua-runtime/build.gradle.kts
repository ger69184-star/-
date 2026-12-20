plugins {
    id("com.android.library")
}

android {
    namespace = "com.example.overlaypanel.lua"
    compileSdk = 34

    defaultConfig {
        minSdk = 29

        // host.call (вызов функции по адресу-трумпилин) реализован для
        // arm64-v8a и x86_64; на armeabi-v7a библиотека работает, но
        // host.call вернёт Lua-ошибку.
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

// Внешних Java-зависимостей у модуля нет: только android.util.Log и JNI.
dependencies {
}

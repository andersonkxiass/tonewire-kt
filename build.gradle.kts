plugins {
    alias(libs.plugins.kotlin.multiplatform)
    alias(libs.plugins.android.library)
}

group = "io.github.andersonkxiass"
version = "0.1.0"

/*
 * Kotlin Multiplatform. The engine is portable C (native/tonewire_audio.c); each target
 * binds it its own way. commonMain holds what is the same everywhere - PlaybackEngine's
 * surface, the event format, the effect codes - jvmMain the desktop binding over JNA and
 * the prebuilt macOS library, androidMain a JNI binding over libtonewire.so, which
 * native/CMakeLists.txt builds with FluidLite and Oboe.
 */
kotlin {
    jvmToolchain(17)

    // PlaybackEngine is an expect class: the same engine on every platform, made from
    // each platform's synth. expect/actual classes are Beta; opted into once.
    compilerOptions {
        freeCompilerArgs.add("-Xexpect-actual-classes")
    }

    jvm()

    androidTarget {
        compilerOptions {
            jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17)
        }
        // Instrumented tests run on a device: the output and the synth are real there.
        instrumentedTestVariant.sourceSetTree.set(org.jetbrains.kotlin.gradle.plugin.KotlinSourceSetTree.test)
    }

    sourceSets {
        jvmMain.dependencies {
            // The binding is JNA; nothing of it shows in the public API.
            implementation(libs.jna)
        }
        commonTest.dependencies {
            implementation(kotlin("test"))
        }
        jvmTest.dependencies {
            implementation(kotlin("test-junit"))
        }
        androidInstrumentedTest.dependencies {
            implementation(kotlin("test-junit"))
            implementation("androidx.test:runner:1.6.2")
            implementation("androidx.test.ext:junit:1.2.1")
        }
    }
}

tasks.named<Test>("jvmTest") {
    useJUnit()
    // FluidSynthPlaybackTest runs only when given a FluidSynth and a SoundFont; pass them on.
    listOf("tonewire.test.fluidsynth", "tonewire.test.soundfont").forEach { key ->
        System.getProperty(key)?.let { systemProperty(key, it) }
    }
}

android {
    namespace = "io.github.andersonkxiass.tonewire"
    compileSdk = libs.versions.android.compileSdk.get().toInt()
    ndkVersion = libs.versions.ndk.get()

    defaultConfig {
        minSdk = libs.versions.android.minSdk.get().toInt()
        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
        consumerProguardFiles("consumer-rules.pro")
        externalNativeBuild {
            cmake {
                arguments += listOf(
                    "-DANDROID_STL=c++_shared",
                    // Android 15 can run with 16 KB pages; a library aligned to 4 KB cannot
                    // be mapped there at all, and Play refuses the upload. r27 needs asking.
                    "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON",
                )
            }
        }
        ndk {
            // What current phones ship. Each builds Oboe and FluidLite from source.
            abiFilters += listOf("arm64-v8a", "armeabi-v7a", "x86_64")
        }
    }

    externalNativeBuild {
        cmake {
            path = file("native/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

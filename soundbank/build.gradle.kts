plugins {
    alias(libs.plugins.kotlin.multiplatform)
    alias(libs.plugins.android.library)
}

group = "io.github.andersonkxiass"
version = "0.1.0"

/*
 * A General MIDI soundbank for the synth: GeneralUser GS (see NOTICE.md), as the
 * classpath resource soundbank-gm/GeneralUser-GS.sf2, with its licence beside it.
 * No code. An app that wants the file itself at build time - to split it, say - reads
 * it from src/commonMain/resources/soundbank-gm in this folder.
 */
kotlin {
    jvmToolchain(17)
    jvm()
    androidTarget {
        compilerOptions { jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17) }
    }
    @OptIn(org.jetbrains.kotlin.gradle.ExperimentalWasmDsl::class)
    wasmJs { browser() }
}

android {
    namespace = "io.github.andersonkxiass.tonewire.soundbank"
    compileSdk = libs.versions.android.compileSdk.get().toInt()
    defaultConfig { minSdk = libs.versions.android.minSdk.get().toInt() }
    // commonMain resources do not reach the Android artifact by themselves: the one
    // committed font is added as Java resources, so the classloader finds it there too.
    sourceSets["main"].resources.srcDir("src/commonMain/resources")
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

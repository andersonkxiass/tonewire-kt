plugins {
    alias(libs.plugins.kotlin.multiplatform)
}

group = "io.github.andersonkxiass"
version = "0.1.0"

/*
 * Kotlin Multiplatform. The engine is portable C (native/tonewire_audio.c); each target
 * binds it its own way. commonMain holds what is the same everywhere - the event format,
 * the effect codes, the plugin slots - and jvmMain the desktop binding, over JNA.
 */
kotlin {
    jvmToolchain(17)

    jvm()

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
    }
}

tasks.named<Test>("jvmTest") {
    useJUnit()
    // FluidSynthPlaybackTest runs only when given a FluidSynth and a SoundFont; pass them on.
    listOf("tonewire.test.fluidsynth", "tonewire.test.soundfont").forEach { key ->
        System.getProperty(key)?.let { systemProperty(key, it) }
    }
}

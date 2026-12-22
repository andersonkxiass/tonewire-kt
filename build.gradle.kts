plugins {
    alias(libs.plugins.kotlin.jvm)
}

group = "io.github.andersonkxiass"
version = "0.1.0"

kotlin {
    jvmToolchain(17)
}

dependencies {
    // The binding is JNA; nothing of it shows in the public API.
    implementation(libs.jna)

    testImplementation(kotlin("test-junit"))
}

tasks.test {
    useJUnit()
    // FluidSynthPlaybackTest runs only when given a FluidSynth and a SoundFont; pass them on.
    listOf("tonewire.test.fluidsynth", "tonewire.test.soundfont").forEach { key ->
        System.getProperty(key)?.let { systemProperty(key, it) }
    }
}

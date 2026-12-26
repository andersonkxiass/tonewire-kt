/*
 * Tonewire, as a build of its own.
 *
 * An app uses it with includeBuild("path/to/tonewire-kt") in its settings, and Gradle
 * substitutes it for the coordinate io.github.andersonkxiass:tonewire. Its Kotlin version
 * must match the app's: a composite runs one Kotlin Gradle plugin per daemon.
 */
rootProject.name = "tonewire"

pluginManagement {
    repositories {
        google()
        mavenCentral()
        gradlePluginPortal()
    }
}

dependencyResolutionManagement {
    repositories {
        google()
        mavenCentral()
    }
}

// GeneralUser GS as a classpath resource, for apps that want a General MIDI bank to
// load into the synth: io.github.andersonkxiass:tonewire-soundbank.
include(":tonewire-soundbank")
project(":tonewire-soundbank").projectDir = file("soundbank")

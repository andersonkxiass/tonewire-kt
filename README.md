# tonewire

A real-time audio engine for JVM apps on macOS: live instrument input with Neural Amp
Modeler amps, SoundFont playback through a mixer, and CLAP/VST3 plugins run out of
process. The audio runs in C on the device's own thread; Kotlin only drives it.

Why native: a JVM thread cannot meet a millisecond audio deadline (GC safepoints and
deoptimisation pause it). So every render callback is C, and the JVM touches only the
control path - open, set a gain, read a meter - through JNA.

## What is in it

**Live input** (`tonewire_live.h`, Kotlin `LiveAudio`)
- Device list with transport (USB, built-in, Bluetooth, AirPlay, aggregate...), hot-plug
  detection, and microphone permission (TCC).
- Input to output with one callback when it is one device; across two devices through a
  private aggregate device on one clock, falling back to a drift-corrected ring.
- Mono or stereo-pair input, input/output gain, meters, clip and xrun counts, a tap for a
  tuner, and the honest end-to-end latency (device, safety offset, buffer and stream on
  each side).
- An effect chain of two slots, amp then cabinet, running
  [Neural Amp Modeler](https://github.com/sdatkinson/NeuralAmpModelerCore) captures
  (`.nam`) and impulse responses (`.wav`); models swap without a lock or a click.
- Up to eight pedals around the amp: before it (mono, on the guitar) or after the cabinet
  (stereo). A pedal is a built-in effect (noise gate, overdrive, delay, reverb) or a CLAP
  plugin, yours included; parameters reach the audio thread through a queue.
- An output limiter (peaks held under -1 dBFS, no lookahead), so the volume can go above
  unity without clipping.
- Restores any device sample rate it changed, on close.

**Playback** (`tonewire_engine.h`, Kotlin `PlaybackEngine`)
- An output device (miniaudio), a sample-accurate event queue into a SoundFont synth,
  strips with gain, pan, mute, solo, inserts and meters; offline stem rendering.
- The engine itself is portable C; see [Portable core](#portable-core).
- Built-in insert effects (reverb, echo, gate, EQ, compressor, de-esser, stereo width,
  limiter and more), alone or several as one [chain](#effect-chains), and CLAP and VST3 plugins, hosted in a child
  process (`tonewire-plugin-host`) so a crashing plugin mutes its channel instead of
  taking the app down.
- The synth is the caller's: the engine takes a FluidSynth handle and its functions at
  runtime, and neither links nor ships FluidSynth.

**Offline** (Kotlin `NamModel`, `OfflineEffect`): runs a `.nam` model, a built-in effect or
a chain of them over a buffer, to export a recording and for tests and tools.
`OfflineEffect` is on Android too.

## Pedals

```kotlin
stream.setPedal(0, BuiltInEffect.GATE, PedalPosition.PRE, floatArrayOf(-55f, 80f))
stream.setPedal(1, BuiltInEffect.OVERDRIVE, PedalPosition.PRE, floatArrayOf(0.6f, 0.5f, 0.5f))
stream.setPedalParam(1, DriveParam.GAIN, 0.8f)

ClapPlugins.setSearchPath("/path/to/tonewire-kt/plugins/build")   // optional extra folder
val params = stream.setPedalPlugin(2, "io.github.andersonkxiass.tonewire.drive", PedalPosition.PRE)
stream.setPedalParam(2, params.first().id, 0.7f)
```

A CLAP pedal runs in the app's process: a plugin that crashes takes the app with it.

## Effect chains

An `EffectChain` is several built-in effects run in order as one. The same chain goes in an
engine insert to be heard and in an `OfflineEffect` to be exported; it is the same C in
both, so the two are the same samples.

```kotlin
val chain = EffectChain(
    EffectStep(BuiltInEffect.EQ, mapOf(EqParam.LOW_CUT_HZ to 90f, EqParam.TREBLE_DB to 3f)),
    EffectStep(BuiltInEffect.COMPRESSOR, mapOf(CompressorParam.THRESHOLD_DB to -24f)),
    EffectStep(BuiltInEffect.DE_ESSER),
    EffectStep(BuiltInEffect.LIMITER),
)

// Heard: one insert slot, its knobs turned while it plays.
engine.setInsert(strip = 0, slot = 0, chain)
engine.setInsertParam(0, 0, EffectChain.param(step = 1, CompressorParam.RATIO), 6f)
engine.setInsertParam(0, 0, EffectChain.bypass(step = 2), 1f)
engine.setInsertParam(0, 0, EffectChain.MIX, 0.8f)      // against the unprocessed signal

// Exported: in place, in blocks of any size.
OfflineEffect.create(chain, sampleRate = 48_000.0).use { fx ->
    fx.process(left, right)                              // the output is fx.latencyFrames late
}
```

Bypassing a step and mixing in the dry signal stay lined up with the compressor's
look-ahead. To add, remove or reorder effects, set a new chain.

## Playing recordings

A `TrackPlayer` is a sound source for the engine, like a synth, made of recordings: one
`AudioClip` per track, each on the strip of the same number, on one transport. It works the
same on the JVM and Android.

```kotlin
val clip = AudioClip(frames, channels = 1)               // outside the Java heap
clip.write(at = 0, samples)                              // whole, or as a decoder gives it

val player = TrackPlayer(sampleRate = 48_000.0)          // the clips' rate: nothing resamples
player.setTrack(0, clip)
val engine = PlaybackEngine.create(player).also { it.start() }
engine.setInsert(strip = 0, slot = 0, chain)             // heard as it will be exported

player.play()
player.seek(frame = 96_000)
player.setLoop(start = 96_000, end = 192_000)
```

Starting, stopping, seeking and looping are faded over 5 ms, so they do not click. With
`tracks = 2`, a voice plays through its chain over a backing track.

## Writing plugins

`plugins/pedals/` builds the engine's gate and overdrive as CLAP plugins, from the same
`native/tonewire_effects.c` the live chain runs, so they sound the same in a DAW and in
the app. It is a template for your own: add the DSP as a `tonewire_effect` in
`tonewire_effects.c`, then a table entry (descriptor, parameters, effect type) in
`tonewire_pedals_clap.c`.

```
plugins/build-pedals-clap-macos.sh            # -> plugins/build/Tonewire Pedals.clap
plugins/build-pedals-clap-macos.sh --install  # and copy to ~/Library/Audio/Plug-Ins/CLAP
plugins/test-pedals-clap-macos.sh             # build, then check it from a minimal host
```

The bundle is signed ad hoc, which is enough on the Mac that built it. To give it to
someone else, sign it with a Developer ID and notarize it. For VST3 and AU, wrap the same
binary with [clap-wrapper](https://github.com/free-audio/clap-wrapper).

## Use it from Gradle

The library is a build of its own. Include it from your settings:

```kotlin
// settings.gradle.kts
includeBuild("../tonewire-kt")
```

```kotlin
// build.gradle.kts, a JVM project
dependencies {
    implementation("io.github.andersonkxiass:tonewire")
}

// or a Kotlin Multiplatform one
kotlin {
    sourceSets {
        jvmMain.dependencies { implementation("io.github.andersonkxiass:tonewire") }
    }
}
```

It is a Kotlin Multiplatform library with two targets:

| Target | Binding | Synth | Output | Extras |
|---|---|---|---|---|
| JVM (macOS) | JNA over the prebuilt `libtonewire.dylib` | FluidSynth, the app's own (`FluidSynthRef`) | miniaudio (CoreAudio) | live input, NAM, CLAP/VST3 plugins, offline stems |
| Android | JNI over `libtonewire.so`, built from `native/CMakeLists.txt` | FluidLite, built in (`FluidLiteSynth`) | Oboe | offline effects and chains, recordings (`TrackPlayer`, on the JVM too) |

`PlaybackEngine` is the same class on both (an `expect class` in `commonMain`); only making
one differs, because the synth does:

```kotlin
// Android
val synth = FluidLiteSynth.create(sampleRate = 48_000.0)
synth.load("/path/bank.sf2")
val engine = PlaybackEngine.create(synth, sampleRate = 48_000.0).also { it.start() }
engine.send(MidiEvent.programChange(channel = 0, bank = 0, program = 0))
engine.send(MidiEvent.noteOn(channel = 0, key = 60, velocity = 100))
```

FluidLite is not thread-safe, so on Android every message goes through the engine -
`send` to play now, `schedule` to play at a frame - and the audio thread applies it.
FluidLite is one stereo source: it plays on strip 0. The Android build needs the NDK
named in `gradle/libs.versions.toml`; it fetches Oboe and FluidLite at pinned versions.

Your Kotlin version must match this build's (`gradle/libs.versions.toml`): a composite
build runs one Kotlin Gradle plugin.

```kotlin
val input = LiveAudio.devices().first { it.hasInput }
val output = LiveAudio.devices().first { it.isDefaultOutput }
LiveAudio.open(input, 0, output, bufferFrames = 128, sampleRate = 48000.0).use { stream ->
    stream.loadSlot(ChainSlot.AMP, File("amp.nam"))
    stream.monitor = true
    println("latency ${stream.latencyMillis()} ms")
    Thread.sleep(10_000)
}
```

A macOS app that opens input needs `NSMicrophoneUsageDescription` in its Info.plist.

## Playback

The engine plays a FluidSynth instance you made and loaded SoundFonts into; tonewire
neither links nor ships FluidSynth. Give each MIDI channel its own stereo pair
(`synth.audio-groups` and `synth.audio-channels` = the channel count) and every channel
becomes a mixer strip.

```kotlin
// synth: a fluid_synth_t* from your own FluidSynth binding
val engine = PlaybackEngine.create(
    FluidSynthRef(Pointer.nativeValue(synth), "/path/to/libfluidsynth.dylib"),
    channels = 16,
)
engine.start()

val now = engine.samplePosition + 4410          // 100 ms ahead of the clock
engine.schedule(
    longArrayOf(now, now + 44100),
    intArrayOf(MidiEvent.noteOn(0, 60, 100), MidiEvent.noteOff(0, 60)),
)
engine.setGain(0, 0.8f)
engine.setInsert(PlaybackEngine.MASTER, 0, BuiltInEffect.REVERB)
engine.setInstrument(9, "com.vendor.drums")     // a CLAP or VST3 instrument takes channel 10
```

Events land on the sample they were queued for. Program and bank changes are not events
the engine carries: make them on the synth. To export, stop the device and render
offline; each strip's stem is captured on its way into the mix, so the stems sum to it:

```kotlin
engine.stop()
engine.OfflineRender(1024).use { render ->
    render.render(1024)
    val mix = render.masterLeft(1024)
    val piano = render.stemLeft(0, 1024)
}
```

`Vst3Plugins.scan()` and `ClapPlugins.scan()` list what can go in a slot, and
`PlaybackEngine.isolatePlugins(true)` runs plugins loaded afterwards in a child process each.

## Native build

The prebuilt `libtonewire.dylib` and `tonewire-plugin-host` (arm64 and x86_64) are in
`src/jvmMain/resources/tonewire/`. To rebuild them after editing `native/`:

```
native/build-tonewire-macos.sh        # the library (~6 min: the NAM sources are C++20)
native/build-plugin-host-macos.sh     # the plugin host child process
native/build-clap-test-plugin-macos.sh  # the CLAP fixture the tests load
native/build-test-synth-macos.sh      # the stand-in synth the playback tests drive
```

Requires the Xcode command line tools. The first build fetches the Neural Amp Modeler core
and Eigen at pinned commits (`native/fetch-nam-sources.sh`). On x86_64 the NAM code is built
with AVX2 and FMA (about 25% less CPU), so it needs a Haswell or later Intel Mac.

## Tests

```
./gradlew jvmTest
```

The live-audio tests list the real devices and open a route only when microphone access
was already granted; they never trigger the system's permission prompt.

On Android, the device tests generate a one-preset sine SoundFont, play it through
FluidLite and Oboe on a connected phone, and read the engine's meters and clock:

```
./gradlew connectedDebugAndroidTest
```

The playback tests render offline against a stand-in synth, and open the output device once
(playing silence). To also run them against a real FluidSynth and SoundFont:

```
./gradlew jvmTest -Dtonewire.test.fluidsynth=/path/libfluidsynth.dylib \
               -Dtonewire.test.soundfont=/path/bank.sf2
```

## Portable core

The playback engine (`tonewire_audio.c`) depends on no platform. What differs between
platforms sits behind three headers, and a build links one implementation of each:

| Seam | Header | Desktop | Elsewhere |
|---|---|---|---|
| Sound source | `tonewire_synth.h` | FluidSynth, bound by address (`tonewire_synth_fluidsynth.c`) | FluidLite on Android (`tonewire_synth_fluidlite.c`) |
| Output device | `tonewire_device.h` | miniaudio: CoreAudio, WASAPI, PulseAudio/ALSA (`tonewire_device_miniaudio.c`) | Oboe on Android (`tonewire_device_oboe.cpp`) |
| Plugin hosting | `tonewire_plugins.h` | CLAP, VST3, out-of-process bridge (`tonewire_plugins.c`) | none (`tonewire_plugins_none.c`) |

`tonewire_engine_create_with_synth` takes any source; `tonewire_engine_create` is the
FluidSynth shortcut the Kotlin binding uses. Live input (`tonewire_live.c`) is still
CoreAudio-only.

To check that the core stays portable, build it with gcc on Linux and run its smoke test
there (needs Docker):

```
native/check-portable-linux.sh
```

## License

MIT, see `LICENSE`. The library is built with third-party code under MIT and MPL-2.0
licenses; see `THIRD_PARTY_NOTICES.md` for what an app that ships it must include.

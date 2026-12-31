# Third-party notices

Tonewire's own code is MIT (see `LICENSE`). The native library is built with the code
below, each under its own license. An app that ships Tonewire must carry these notices,
for example in its About box or a licenses file.

| Component | License | How it is used | Where |
|---|---|---|---|
| [miniaudio](https://github.com/mackron/miniaudio) 0.11.26 | public domain or MIT-0 (no notice required) | compiled in; the playback output device | `native/vendor/miniaudio/` |
| [Oboe](https://github.com/google/oboe) 1.10.0 | Apache-2.0, © 2016 The Android Open Source Project | compiled into the Android library; its output | fetched by `native/CMakeLists.txt` |
| [FluidLite](https://github.com/divideconcept/FluidLite) | LGPL-2.1 | compiled into the Android library; the synth | fetched by `native/CMakeLists.txt` (pinned commit) |
| [CLAP](https://github.com/free-audio/clap) | MIT, © 2021 Alexandre Bique | headers, to host CLAP plugins | `native/vendor/clap/`, `native/vendor/CLAP-LICENSE` |
| [VST 3 SDK](https://github.com/steinbergmedia/vst3sdk) (pluginterfaces) | MIT, © 2025 Steinberg Media Technologies GmbH | headers and four `pluginterfaces/base` sources, to host VST3 plugins | `native/vendor/vst3/`, `native/vendor/VST3-LICENSE` |
| [NeuralAmpModelerCore](https://github.com/sdatkinson/NeuralAmpModelerCore) | MIT, © 2023 Steven Atkinson | compiled in; runs `.nam` amp captures | fetched by `native/fetch-nam-sources.sh` |
| [nlohmann/json](https://github.com/nlohmann/json) | MIT, © 2013-2025 Niels Lohmann | header-only, reads `.nam` files | inside the NAM checkout |
| [Eigen](https://gitlab.com/libeigen/eigen) | MPL-2.0 | header-only, used unmodified | fetched by `native/fetch-nam-sources.sh` |
| [sfizz](https://github.com/sfztools/sfizz) 2.0.0 (commit f5ad77c) | BSD-2-Clause, © 2021-2023 sfizz contributors | a prebuilt `libsfizz.dylib` shipped beside FluidSynth on macOS, opened at runtime to play SFZ instruments | `src/jvmMain/resources/native/macos-*/libsfizz.dylib`, `native/vendor/SFIZZ-LICENSE` |

Eigen is MPL-2.0: a binary that includes it must say where its source can be obtained.
The exact commit is pinned in `native/fetch-nam-sources.sh`.

On the desktop, FluidSynth (LGPL-2.1) is **not** part of Tonewire: an app that wants
SoundFont playback loads FluidSynth itself and hands the engine its functions at runtime,
so nothing of it is compiled or linked there.

On Android, FluidLite (LGPL-2.1) **is** compiled into `libtonewire.so`. It is statically
linked into a shared library that the app loads, so an app shipping it must carry
FluidLite's license and notice, and offer FluidLite's source (or a written offer for it).
The exact commit is pinned in `native/CMakeLists.txt`.

On macOS, `libsfizz.dylib` is shipped in the jar but not linked: `tonewire_sfizz.c` opens
it by path when an `sfz:` instrument is chosen. It is BSD-2-Clause, so an app shipping it
must reproduce sfizz's copyright notice and license (`native/vendor/SFIZZ-LICENSE`) in its
documentation or About box. It was built from sfizz 2.0.0 with
`-DSFIZZ_SHARED=ON -DSFIZZ_JACK=OFF -DSFIZZ_RENDER=OFF -DSFIZZ_USE_SNDFILE=OFF`, once per
architecture, and its install name set to `@loader_path/libsfizz.dylib`.

That build compiles these into the library, each of which needs its notice carried too:

| Component | License |
|---|---|
| [Abseil](https://github.com/abseil/abseil-cpp) | Apache-2.0 |
| [SIMDe](https://github.com/simd-everywhere/simde) | MIT |
| [pugixml](https://github.com/zeux/pugixml), Arseny Kapoulkine | MIT |
| [atomic_queue](https://github.com/max0x7ba/atomic_queue), Maxim Egorushkin | MIT |
| [Surge tuning library](https://github.com/surge-synthesizer/tuning-library), Paul Walker | MIT |
| [MDA](https://sourceforge.net/projects/mda-vst/) effects, Paul Kellett | MIT |
| [libaiff](https://github.com/mtrillo/libaiff), Marco Trillo | MIT |
| [dr_libs](https://github.com/mackron/dr_libs), David Reid | MIT-0 (no notice required) |
| [stb_vorbis](https://github.com/nothings/stb), Sean Barrett | public domain or MIT |
| [WavPack](https://github.com/dbry/WavPack), David Bryant | BSD-3-Clause |
| [KISS FFT](https://github.com/mborgerding/kissfft), Mark Borgerding | BSD-3-Clause |
| cephes, Stephen Moshier | BSD-3-Clause |
| [cpuid](https://github.com/steinwurf/cpuid), Steinwurf ApS | BSD-3-Clause |
| [hiir](http://ldesoras.free.fr/prod.html), Laurent de Soras | WTFPL v2 |
| [faust-libraries](https://github.com/grame-cncm/faustlibraries), GRAME, Julius O. Smith III, Eric Tarr | STK-4.3 and LGPL with the Faust exception (generated code may be shipped under any license) |

The list follows sfizz's own README ("Dependencies and licenses"); each license text is in
that component's source, fetched by sfizz's build.

## Test fixtures

`native/testdata/nam/wavenet.nam` and `wavenet_a1_standard.nam` come from
NeuralAmpModelerCore's `example_models/` (MIT). They exercise code paths and are not amps
worth playing. Real captures are published by their creators, each under their own terms.

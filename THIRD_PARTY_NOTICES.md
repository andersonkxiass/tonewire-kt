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

Eigen is MPL-2.0: a binary that includes it must say where its source can be obtained.
The exact commit is pinned in `native/fetch-nam-sources.sh`.

On the desktop, FluidSynth (LGPL-2.1) is **not** part of Tonewire: an app that wants
SoundFont playback loads FluidSynth itself and hands the engine its functions at runtime,
so nothing of it is compiled or linked there.

On Android, FluidLite (LGPL-2.1) **is** compiled into `libtonewire.so`. It is statically
linked into a shared library that the app loads, so an app shipping it must carry
FluidLite's license and notice, and offer FluidLite's source (or a written offer for it).
The exact commit is pinned in `native/CMakeLists.txt`.

## Test fixtures

`native/testdata/nam/wavenet.nam` and `wavenet_a1_standard.nam` come from
NeuralAmpModelerCore's `example_models/` (MIT). They exercise code paths and are not amps
worth playing. Real captures are published by their creators, each under their own terms.

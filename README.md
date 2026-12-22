# FH Bass Control 2

Pitch-tracking bass enhancer: follows every note and adds sub, harmonics and resonance.

[![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/Z6C22C3YPM)

![FH Bass Control 2](docs/screenshot.png)

Part of [Faderhaus](https://github.com/Faderhaus-vst), the free open-source plugin suite for Windows. The easiest way to install it is the Faderhaus app.

## Build

Requirements: Windows 10/11, Visual Studio 2022 (Desktop development with C++), CMake 3.22 or newer, Git.

```
git clone --recursive https://github.com/Faderhaus-vst/fh-bass-control-2.git
cd fh-bass-control-2
cmake -S . -B build -A x64
cmake --build build --config Release
```

The `--recursive` matters: JUCE and the other libraries come in as git submodules. The built files land under `build\..._artefacts\Release\`.

## License

FH Bass Control 2 is licensed under the [GNU Affero General Public License v3.0](LICENSE).

Third-party code:

- [JUCE](https://github.com/juce-framework/JUCE) (AGPLv3 / commercial dual licence) as a git submodule in `libs/JUCE`. JUCE bundles the Steinberg VST3 SDK (MIT).
- `kit/` is a copy of [PB Kit](https://github.com/Faderhaus-vst/pb-kit) and `design/` a copy of the [Design System](https://github.com/Faderhaus-vst/design-system); both are AGPLv3 and are changed there, not here.

## Contributing

Issues welcome; this repo is maintained by the owner, pull requests may not be merged.

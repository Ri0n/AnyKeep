# Local Whisper

Enable **Local Whisper** under Settings → Plugins. Open its settings to choose
a multilingual model. Tiny is the default (78 MB), Base uses 148 MB and Small
uses 488 MB. Inference also requires additional RAM. Language detection is
enabled by default. Turn it off to request the system language instead.

Use **Recognition context** to suggest spellings for dictation and audio
transcription. For example, “Собираем AnyKeep через CMake. Проверяем QML
и GitHub Actions.” The optional text is stored locally and passed to Whisper
as its initial prompt. It does not change language detection or enforce a
vocabulary. Clear the field and apply to disable the hint.

Click **Download** to fetch the selected model from Hugging Face before
applying the settings. The download continues after closing settings. Reopen
the form to see the model name and progress or click **Cancel download**.
Closing AnyKeep or shutting down the plugin stops the transfer. Downloading
a model does not change the saved selection.

The first dictation or attachment transcription fetches a missing model.
Only the model is requested. The audio stays on the device.
After the download, recognition works offline. AnyKeep checks the SHA-256
digest once before committing the download. Cancelling discards the temporary
file. Recognition loads the cached file directly without hashing it again.
An unreadable, empty or oversized model triggers one fresh download. If a
model no longer loads, select it and click **Delete** to remove its
local file immediately. This leaves the language and model preferences unchanged.
Using that model again downloads it automatically.

While enabled, this plugin takes priority over cloud providers and Android
system dictation. An error ends the request. Disable the plugin to return to
the previously configured providers. The Android system service may use the
network, depending on the service and its settings.

Dictation is limited to two minutes. For recordings up to ten minutes,
available formats depend on the Qt Multimedia decoder.

## Building and testing

CMake uses an installed whisper.cpp package or builds the CPU backend at the
revision in `dependencies.lock.json` when source fallbacks are enabled. Builds
without Qt Multimedia or either source of whisper.cpp skip the plugin in AUTO
mode. Use `ANYKEEP_PLUGIN_ENABLE_localwhisper=ON` to require it or OFF to omit it.

Bundled whisper.cpp and ggml use compiler optimization even in Debug with
GCC and Clang using GNU-style flags. AnyKeep and plugin code retain their
normal debug settings. On single-architecture x86-64 builds with GCC or
GNU-style Clang, portable builds include ggml's optional llamafile matrix
kernel. It runs only when the CPU and OS support AVX2, FMA and F16C.
Unsupported processors and matrix shapes use ggml's baseline implementation.
No extra shared library is needed.

For a local build on the machine that will run it,
configure with `-DANYKEEP_WHISPER_NATIVE=ON` to allow ggml to use the build
CPU's instruction set. Keep this off for distribution. Cross builds ignore
the option. Installed whisper.cpp packages are unaffected.

Normal tests do not download models. For the optional integration check, use
the speech sample included with the pinned whisper.cpp source. With a desktop
build in `build`, run the following from the repository root.

```sh
cmake --build build --target localwhisper_test
ANYKEEP_WHISPER_JFK_WAV="$PWD/build/_deps/anykeep_whisper-src/samples/jfk.wav" \
  ctest --test-dir build -R '^localwhisper_test$' --no-tests=error --output-on-failure --timeout 300
```

The test loads the plugin, checks cancellation and recording limits, then
transcribes the sample twice using Qt test paths. The second pass verifies
that no download progress was emitted.

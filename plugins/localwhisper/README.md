# Local Whisper

Enable **Local Whisper** under Settings → Plugins. Open its settings to choose
a speech model. Multilingual Tiny is the default. Each version is downloaded and
removed independently. Quantized versions use less storage and can affect
speed and recognition accuracy. Inference requires additional RAM.

| Model | Original | Q5_1 | Q8_0 |
| --- | ---: | ---: | ---: |
| Tiny | 78 MB | 32 MB | 44 MB |
| Base | 148 MB | 60 MB | 82 MB |
| Small | 488 MB | 190 MB | 264 MB |

**Large v3 Turbo Q5_0** is an additional multilingual download (574 MB).
It uses the same language detection and recognition context settings as Small.

## Fine-tuned models

- **Tiny · Русский** (78 MB) and **Base · Русский** (148 MB) always use the
  Russian language token, independent of system locale and detection settings.
  The GGML conversions of lutskivd/whisper-russian-finetune-v2 and
  CheeLi03/whisper-base-rus-8 are hosted by wabisabisocial
  ([Tiny](https://huggingface.co/wabisabisocial/whisper-tiny-russian-ggml),
  [Base](https://huggingface.co/wabisabisocial/whisper-base-russian-ggml)).
- **Small · DE/EN/ES/PL** (488 MB) is a [Jevvellabs fine-tune](https://huggingface.co/Jevvellabs/whisper-small-cs-de-en-es-pl)
  for switching between German, English, Spanish and Polish.

For Russian mixed with English terms, compare the Russian models with the
original multilingual Small using the same recording and recognition context.
Switching models preserves the language detection setting.

Language detection is enabled by default for multilingual models. Turn it off to request the system
language instead. The bundled engine reuses the first audio window encoded
during detection when the offset and audio context match.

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
normal debug settings. Portable x86-64 desktop packages for Linux, Windows
and Intel macOS include a baseline GGML CPU module and optimized AVX2,
AVX2 with AVX-VNNI (on supported compilers) and AVX-512 modules. Keep the
installed `whisper-cpu` directory beside the plugin. The first recognition
job checks OS vector support and lets GGML validate CPU features before
initializing a module. The log reports the selected variant.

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

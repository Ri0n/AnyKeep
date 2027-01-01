# Local punctuation

Enable Local punctuation in Plugins alongside a speech provider. The plugin
is off by default. It runs after dictation and audio transcription, before
inserting the result. It skips text without Russian letters. The model
sees lowercased tokens, but the output keeps the source spelling of Latin
terms such as QtQuick and C++, existing punctuation and whitespace.

On first use the plugin downloads [RUPunct Small INT8](https://huggingface.co/ekhodzitsky/rupunct-small-onnx)
(MIT) plus tokenizer.json and config.json. No speech or transcript is sent.
Downloads continue after closing settings. Settings also allow downloading
in advance, cancelling or deleting the model. Each file is checked against
its pinned SHA-256 before committing it under AppLocalDataLocation in
speech-models/rupunct-small-v1. If download or inference fails, the original
transcript is used. To replace a damaged model, delete it and download again.

The plugin uses CPU ONNX Runtime. Provide the target SDK via CMAKE_PREFIX_PATH
or ANYKEEP_ORT_INCLUDE and ANYKEEP_ORT_LIBRARY. Native Linux x86-64 and
AArch64 builds with dependency fallbacks enabled can fetch a pinned Microsoft
runtime when the SDK is missing. Other platforms require the target SDK and
its shared library at runtime.

Run ctest -R punctuation_test for offline tests. Set ANYKEEP_TEST_RUPUNCT=1
to include a real download and inference with a desktop plugin build.
For a manual check, dictate
a Russian question containing Qt and QML, close and reopen settings during
download, then repeat offline. Try cancelling a fresh download and verify
the unmodified transcript is inserted once.

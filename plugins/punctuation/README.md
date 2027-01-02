# Local punctuation

Enable Local punctuation alongside a speech provider for dictation and audio
transcription. The plugin is off by default. Choose a model in its settings
and apply the change. New jobs use the saved selection. Running jobs keep
their original model.

**Automatic** (default) passes through transcripts with sentence punctuation
or clause separators such as a comma after a word. This check happens before
downloading or running the model. **Always** processes every eligible
transcript, including text already punctuated by the speech provider.
Disable the plugin to turn restoration off.

| Model | Download | Use |
| --- | --- | --- |
| [RUPunct Small INT8](https://huggingface.co/ekhodzitsky/rupunct-small-onnx) (MIT) | ~29 MB | Default for Russian. Skips transcripts without Russian letters. |
| [PCS Multilingual](https://huggingface.co/1-800-BAD-CODE/punct_cap_seg_47_language) (Apache-2.0) | ~234 MB | 47 languages including English and Russian, without language selection. |

No speech or transcript is sent by this plugin. The selected model downloads
on first use. Its files are verified against pinned SHA-256 digests before
being committed under AppLocalDataLocation/speech-models in rupunct-small-v1
or pcs-47-v1. Each model has independent progress, download, cancel and
delete controls. Downloads continue after closing settings. If download or
inference fails, the editor receives the original transcript.

PCS uses overlapping windows of 126 SentencePiece tokens plus BOS and EOS.
The model sees lowercase text. The plugin applies predicted punctuation
and initial capitals to the original spans to preserve whitespace and the
spelling of mixed-case terms. It does not reformat paragraphs.

## Build and test

Both models use CPU ONNX Runtime. Supply the target SDK via CMAKE_PREFIX_PATH
or ANYKEEP_ORT_INCLUDE and ANYKEEP_ORT_LIBRARY. Native Linux x86-64 and
AArch64 builds with dependency fallbacks enabled can fetch the pinned
Microsoft runtime. Other platforms require the target SDK.

PCS additionally requires SentencePiece. Native builds with dependency
fallbacks enabled can build the pinned static library automatically.
For cross builds or offline packaging, provide the target SDK via
ANYKEEP_SPM_INCLUDE and ANYKEEP_SPM_LIBRARY. Without SentencePiece,
only RUPunct is offered. Deploy any shared SDK libraries with the plugin.

Run ctest -R punctuation_test for offline coverage. Set ANYKEEP_TEST_PCS=1
or ANYKEEP_TEST_RUPUNCT=1 to include real model downloads and inference
in a desktop plugin build. For manual testing, switch models during a
download, reopen settings, then dictate in each language offline.

# Patches for the private, pinned whisper.cpp 1.8.7 source only. Fail on
# upstream changes instead of silently applying a partial optimization.
function(replace_once file old new)
  file(READ "${file}" source)
  string(FIND "${source}" "${new}" already)
  if(NOT already EQUAL -1)
    return()
  endif()
  string(FIND "${source}" "${old}" found)
  if(found EQUAL -1)
    message(FATAL_ERROR "Review AnyKeep's whisper.cpp patch for ${file}: ${old}")
  endif()
  string(REPLACE "${old}" "${new}" source "${source}")
  file(WRITE "${file}" "${source}")
endfunction()

replace_once(CMakeLists.txt "cmake_minimum_required(VERSION 3.5)" "cmake_minimum_required(VERSION 3.5...3.10)")

# Keep upstream's architecture flags and baseline-compiled feature probes.
replace_once(ggml/src/CMakeLists.txt "function(ggml_add_cpu_backend_variant tag_name)" [=[function(ggml_add_cpu_backend_variant tag_name)
    if (DEFINED ANYKEEP_WHISPER_VARIANTS AND NOT tag_name IN_LIST ANYKEEP_WHISPER_VARIANTS)
        return()
    endif()]=])

# Language detection encodes offset zero and only reads the cross-attention
# cache. Reuse it for this call's first matching window, never across calls.
replace_once(src/whisper.cpp "    // auto-detect language if not specified" [=[    bool reuse_language_encoder = false;
    // auto-detect language if not specified]=])
replace_once(src/whisper.cpp "        params.language = whisper_lang_str(lang_id);" [=[        params.language = whisper_lang_str(lang_id);
        reuse_language_encoder = params.offset_ms == 0 && params.audio_ctx == state->exp_n_audio_ctx
            && !params.encoder_begin_callback && !params.progress_callback;]=])
replace_once(src/whisper.cpp
  "        if (!whisper_encode_internal(*ctx, *state, seek, params.n_threads, params.abort_callback, params.abort_callback_user_data)) {"
  [=[        const bool reuse = reuse_language_encoder && seek == 0;
        reuse_language_encoder = false;
        if (reuse && params.abort_callback && params.abort_callback(params.abort_callback_user_data)) {
            return -6;
        }
        if (!reuse && !whisper_encode_internal(*ctx, *state, seek, params.n_threads, params.abort_callback, params.abort_callback_user_data)) {]=])

# The plugin provides a UTF-8 path, including on Windows with non-ASCII user names.
replace_once(ggml/src/ggml-backend-reg.cpp "return get_reg().load_backend(path, false);"
             "return get_reg().load_backend(fs::u8path(path), false);")

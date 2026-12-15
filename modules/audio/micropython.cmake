set(AUDIO_MODULE_DIR "${CMAKE_CURRENT_LIST_DIR}")

# esp-sr only ships C libraries and public headers for these targets. On other
# targets the module is silently omitted so the firmware still links.
if((IDF_TARGET STREQUAL "esp32s3") OR (IDF_TARGET STREQUAL "esp32p4") OR (IDF_TARGET STREQUAL "esp32s31"))
  add_library(usermod_audio INTERFACE)
  target_sources(usermod_audio INTERFACE
        ${AUDIO_MODULE_DIR}/src/mod_audio.c
        ${AUDIO_MODULE_DIR}/src/speech/mod_speech.c
        ${AUDIO_MODULE_DIR}/src/speech/mod_wakeword.c
        ${AUDIO_MODULE_DIR}/src/speech/mod_command.c
        ${AUDIO_MODULE_DIR}/src/speech/mod_tts.c
        ${AUDIO_MODULE_DIR}/src/afe/mod_aec.c
        ${AUDIO_MODULE_DIR}/src/codec/mod_codec_common.c
        ${AUDIO_MODULE_DIR}/src/codec/mod_mp3.c
        ${AUDIO_MODULE_DIR}/src/codec/mod_opus.c
        ${AUDIO_MODULE_DIR}/src/effects/mod_effects_common.c
        ${AUDIO_MODULE_DIR}/src/effects/mod_alc.c
        ${AUDIO_MODULE_DIR}/src/effects/mod_rate_cvt.c
        ${AUDIO_MODULE_DIR}/src/effects/mod_bit_cvt.c
        ${AUDIO_MODULE_DIR}/src/effects/mod_ch_cvt.c
        ${AUDIO_MODULE_DIR}/src/pipeline/mod_pipeline.c
        ${AUDIO_MODULE_DIR}/src/dev/mod_es8389.c
    )
  target_include_directories(usermod_audio INTERFACE
        ${AUDIO_MODULE_DIR}/include
    )
  target_link_libraries(usermod INTERFACE usermod_audio)

  list(APPEND MICROPY_QSTRDEFS_PORT
        ${AUDIO_MODULE_DIR}/qstrdefs_audio.h
    )

  # esp-sr registers a compile-time op/kernel subset with esp-dl
  # (esp-sr/tool/esp-sr-req.yml via esp_dl_compile_add_yml()). That trimming is
  # global for the whole firmware, so it also applies to every other consumer
  # of esp-dl in the same build, e.g. the models loaded by esp_vision
  # (ESPDet & friends). Those models then miss ops such as Relu / Concat /
  # MaxPool / Resize / Sigmoid / GlobalAveragePool and dl::Model aborts while
  # deserializing the graph.
  #
  # Register a complementary requirement file so the union keeps both working.
  # esp-dl unions every registered req file, so listing *all* ops esp-dl knows
  # about (spec/ops.yml `ops:`) makes the op set independent of which models a
  # board happens to ship: yolo11n needs Swish / MatMul / Softmax / Transpose /
  # Reshape / Slice, pp_ocr_v6 needs Gelu / HardSigmoid / ReduceMean /
  # InsertZeros, nanotrack_v2 needs Clip / Gemm / Exp, and so on. Ops are cheap
  # to keep compared to Conv kernels, and a missing op aborts dl::Model.
  #
  # Conv kernels are picked at runtime through an opaque packed key
  # (dtype + shape + bias + activation), and a kernel that was stripped makes
  # Conv silently produce no output instead of failing loudly, so they are kept
  # in full for the dtypes the models use. All models shipped in
  # modules/vision/esp_vision/models are INT8, hence the s8 filter; the
  # s16/w8a16 kernels required by WakeNet are contributed by esp-sr's own
  # requirement file. Widen the filter here if an INT16 model is ever added.
  idf_build_get_property(_audio_build_components BUILD_COMPONENTS)
  if("espressif__esp-dl" IN_LIST _audio_build_components)
    idf_component_get_property(_audio_espdl_dir espressif__esp-dl COMPONENT_DIR)
  elseif("esp-dl" IN_LIST _audio_build_components)
    idf_component_get_property(_audio_espdl_dir esp-dl COMPONENT_DIR)
  endif()
  if(_audio_espdl_dir)
    include(${_audio_espdl_dir}/cmake/compile_register.cmake)

    file(STRINGS "${_audio_espdl_dir}/spec/kernels.yml" _audio_abi_line REGEX "^kernel_abi:")
    string(REGEX REPLACE "^kernel_abi:[ \t]*([0-9]+).*" "\\1" _audio_kernel_abi "${_audio_abi_line}")
    if(NOT _audio_kernel_abi)
      set(_audio_kernel_abi 1)
    endif()

    # spec/ops.yml layout: a `groups:` mapping first, then the `ops:` mapping
    # with one `  Name:` key per op. Only keys after `ops:` are op names (the
    # group names use the same 2-space indent).
    file(READ "${_audio_espdl_dir}/spec/ops.yml" _audio_ops_yml)
    string(FIND "${_audio_ops_yml}" "\nops:" _audio_ops_pos)
    if(_audio_ops_pos LESS 0)
      message(FATAL_ERROR "audio: no 'ops:' section in ${_audio_espdl_dir}/spec/ops.yml")
    endif()
    string(SUBSTRING "${_audio_ops_yml}" ${_audio_ops_pos} -1 _audio_ops_section)
    string(REGEX MATCHALL "\n  [A-Za-z_][A-Za-z0-9_]*:" _audio_op_matches "${_audio_ops_section}")

    set(_audio_req "${CMAKE_CURRENT_BINARY_DIR}/usermod_audio.compile_req.yml")
    file(WRITE "${_audio_req}" "kernel_abi: ${_audio_kernel_abi}\nops:\n")
    foreach(_audio_op_match IN LISTS _audio_op_matches)
      string(REGEX REPLACE "[\r\n]  ([A-Za-z_][A-Za-z0-9_]*):" "\\1" _audio_op "${_audio_op_match}")
      file(APPEND "${_audio_req}" "  - ${_audio_op}\n")
    endforeach()
    file(APPEND "${_audio_req}" "kernels:\n")
    file(STRINGS "${_audio_espdl_dir}/spec/kernels.yml" _audio_kernel_lines REGEX "^  - dl_")
    foreach(_audio_kernel_line IN LISTS _audio_kernel_lines)
      string(FIND "${_audio_kernel_line}" "s8" _audio_kernel_s8)
      if(_audio_kernel_s8 EQUAL -1)
        continue()
      endif()
      string(REGEX REPLACE "^  - " "" _audio_kernel "${_audio_kernel_line}")
      file(APPEND "${_audio_req}" "  - ${_audio_kernel}\n")
    endforeach()
    esp_dl_compile_add_yml("${_audio_req}")
  endif()
endif()

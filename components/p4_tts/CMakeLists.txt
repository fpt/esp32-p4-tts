# Only the engine of the language chosen in menuconfig is compiled. third_party/leokani is upstream's code, unchanged:
# its audio ring serves every language.
set(leokani third_party/leokani/src)
set(srcs src/p4_tts.c src/schedule.c src/model_store.c ${leokani}/audio/lk_stream.c)
set(chibi)
if(CONFIG_P4_TTS_LANGUAGE_JAPANESE)
    set(chibi chibi/src/chibi_nn.c chibi/src/chibi_text.c chibi/src/chibi_tts.c chibi/src/chibi_yomi.c
              chibi/src/chibi_vocoder.c chibi/src/chibi_kernels.c chibi/port/chibi_port_esp.c)
    list(APPEND srcs src/chibi_engine.c)
else()
    list(APPEND srcs src/leokani_engine.c src/english_text.c ${leokani}/text/lk_text.c
                     ${leokani}/lk_eng_model.c ${leokani}/lk_eng_ops.c ${leokani}/lk_eng_synth.c ${leokani}/lk_eng_fft_c.c
                     ${leokani}/lk_eng_p4_dot.c src/leokani_release.c)     # it includes lk_eng_p4_linear.c
    set(assembly ${leokani}/lk_eng_p4_asm.S)
endif()
if(chibi)
    set(assembly chibi/src/chibi_kernels_p4.S)
endif()

idf_component_register(SRCS ${srcs} ${chibi} ${assembly}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src chibi/include chibi/src ${leokani}
                       PRIV_REQUIRES esp_hw_support esp_partition esp_rom esp_timer freertos heap)

# Speech must be made faster than it plays, also in a project that is built for size or for debugging.
set_source_files_properties(${srcs} PROPERTIES COMPILE_OPTIONS "-O2")
if(chibi)
    set_source_files_properties(${chibi} PROPERTIES COMPILE_OPTIONS "-O3;-fno-math-errno" COMPILE_DEFINITIONS "CHIBI_P4=1")
endif()

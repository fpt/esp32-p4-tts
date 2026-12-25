# The Japanese engine's sources as a component of their own, with p4_tts's flags
set(p4_tts ../../../../components/p4_tts)
set(srcs chibi_nn.c chibi_text.c chibi_tts.c chibi_yomi.c chibi_vocoder.c chibi_kernels.c)
list(TRANSFORM srcs PREPEND ${p4_tts}/chibi/src/)
idf_component_register(SRCS ${srcs} ${p4_tts}/chibi/port/chibi_port_esp.c ${p4_tts}/src/model_store.c
                            ${p4_tts}/chibi/src/chibi_kernels_p4.S
                       INCLUDE_DIRS ${p4_tts}/chibi/include ${p4_tts}/src
                       PRIV_INCLUDE_DIRS ${p4_tts}/chibi/src
                       REQUIRES esp_partition PRIV_REQUIRES esp_rom esp_timer heap)
target_compile_options(${COMPONENT_LIB} PRIVATE $<$<COMPILE_LANGUAGE:C>:-O3 -fno-math-errno>)
target_compile_definitions(${COMPONENT_LIB} PRIVATE CHIBI_P4=1)

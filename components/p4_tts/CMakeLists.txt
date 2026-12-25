idf_component_register(SRCS "p4_tts.c" "leokani_engine.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES leokani model_store esp_timer heap)

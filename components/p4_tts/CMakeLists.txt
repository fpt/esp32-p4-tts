idf_component_register(SRCS "p4_tts.c" "leokani_engine.c" "model_store.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES leokani esp_partition esp_rom esp_timer heap)

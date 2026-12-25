idf_component_register(SRCS "p4_tts.c" "schedule.c" "english_text.c" "leokani_engine.c" "chibi_engine.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES leokani chibi model_store esp_timer heap)

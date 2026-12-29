idf_component_register(SRCS "mic_input.cpp" "tts_player.cpp" "wake_word.cpp" INCLUDE_DIRS "include"
    REQUIRES audio board esp_timer freertos esp_partition espressif__esp-sr)

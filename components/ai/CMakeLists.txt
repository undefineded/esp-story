idf_component_register(
    SRCS
        "src/ai_config.cpp"
        "src/ai_status.cpp"
        "src/sse_parser.cpp"
        "src/sentence_split.cpp"
        "src/local_intent.cpp"
        "src/prompt.cpp"
        "src/http_client.cpp"
        "src/deepseek_ca.cpp"
        "src/deepseek_asr.cpp"
        "src/deepseek_llm.cpp"
        "src/deepseek_tts.cpp"
        "src/voice_prompts.cpp"
        "src/voice_prompts_data.cpp"
        "src/ai_session.cpp"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES board audio voice connectivity settings json esp_http_client esp-tls mbedtls esp_timer nvs_flash esp_wifi)

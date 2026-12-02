idf_component_register(SRCS "syrinx.cpp" "chorus.cpp" "bird_player.cpp"
    INCLUDE_DIRS "include"
    REQUIRES audio esp_timer)

# The synth is float-heavy and must run in the same 11.6 ms block budget as
# the DMA; the project-wide -Og is not enough.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)

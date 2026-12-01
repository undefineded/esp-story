# The new board replaced the encoder and discrete keys with a TCA8418 behind
# I2C, so the two backends cannot be compiled into the same image: both define
# the Input:: symbols. Select exactly one source set, then register the component
# once so the REQUIRES list is unambiguous.
if(CONFIG_STORYBOX_BOARD_REV_20261126)
    set(input_sources "input_tca8418.cpp" "tca8418.cpp" "hall_none.cpp")
else()
    set(input_sources "../../src/input.cpp" "../../src/hall.cpp")
endif()

idf_component_register(SRCS ${input_sources}
    INCLUDE_DIRS "../../src" "include"
    REQUIRES board esp_driver_i2c esp_driver_gpio esp_timer)

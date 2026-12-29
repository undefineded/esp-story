idf_component_register(SRCS "fram_device.cpp" "eeprom_device.cpp" "i2c_bus.cpp" "board.cpp" INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c esp_driver_gpio)

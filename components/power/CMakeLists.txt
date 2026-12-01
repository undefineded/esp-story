idf_component_register(SRCS "power_service.cpp" "ip5306.cpp" INCLUDE_DIRS "include"
    REQUIRES board display input esp_driver_gpio esp_driver_i2c esp_timer)

idf_component_register(SRCS "main.c" PRIV_REQUIRES esp_phy esp_hw_support esp_system esp_timer nvs_flash)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=register_chipv7_phy")

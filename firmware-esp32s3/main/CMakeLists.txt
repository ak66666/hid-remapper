set(SHARED_SRC_DIR "${CMAKE_CURRENT_LIST_DIR}/../../firmware/src")

idf_component_register(
    SRCS
        "main_esp32s3.cc"
        "${SHARED_SRC_DIR}/remapper.cc"
        "${SHARED_SRC_DIR}/config.cc"
        "${SHARED_SRC_DIR}/crc.cc"
        "${SHARED_SRC_DIR}/descriptor_parser.cc"
        "${SHARED_SRC_DIR}/our_descriptor.cc"
        "${SHARED_SRC_DIR}/globals.cc"
        "${SHARED_SRC_DIR}/quirks.cc"
        "${SHARED_SRC_DIR}/interval_override.cc"
        "${SHARED_SRC_DIR}/tick.cc"
    INCLUDE_DIRS
        "."
        "${SHARED_SRC_DIR}"
    REQUIRES
        esp_tinyusb
        esp_hid
        bt
        nvs_flash
        driver
        esp_timer
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    PERSISTED_CONFIG_SIZE=4096
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -std=gnu++17
    -Wno-missing-field-initializers
    -Wno-narrowing
)

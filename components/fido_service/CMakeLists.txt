idf_component_register(SRCS "fido_service.c" "fido_service_core.c"
                    INCLUDE_DIRS "include"
                    REQUIRES fido fido_u2f fido_ctap2 display mbedtls nvs_flash esp_hw_support freertos)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wframe-larger-than=2048)

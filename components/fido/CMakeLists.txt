idf_component_register(SRCS "fido_ctaphid.c" "fido_usb.c"
                    INCLUDE_DIRS "include"
                    REQUIRES esp_tinyusb esp_hw_support esp_timer)

idf_component_register(SRCS "mk32_main.c"
                    INCLUDE_DIRS "."
                    REQUIRES quantum tmk_core ble web hid_desc tinyusb control fido fido_service
                    display miscs debug led_ctrl pwr_mgmt password_manager)

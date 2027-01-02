idf_component_register(SRCS "password_policy.c" "password_setup_policy.c" "password_picker_policy.c" "password_vault.c" "password_backup.c" "password_admin.c" "password_restore.c" "password_crypto_mbedtls.c" "password_manager.c"
                       INCLUDE_DIRS "include"
                       REQUIRES nvs_flash mbedtls esp_timer esp_hw_support freertos)

idf_component_register(SRCS "fido_common.c" "fido_crypto.c" "fido_keyhandle.c"
                            "fido_attest.c" "fido_counter.c" "fido_store.c"
                            "fido_u2f.c"
                    INCLUDE_DIRS "include"
                    REQUIRES mbedtls)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wframe-larger-than=2048)

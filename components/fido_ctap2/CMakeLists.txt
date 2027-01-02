idf_component_register(SRCS "fido_ctap2_cbor.c" "fido_ctap2_crypto.c"
                            "fido_ctap2_cred.c" "fido_ctap2.c" "fido_ed25519.c"
                    INCLUDE_DIRS "include"
                    REQUIRES fido_u2f mbedtls)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wframe-larger-than=2048)

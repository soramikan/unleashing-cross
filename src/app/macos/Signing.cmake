set(UNL_MACOS_SIGN_TEAM "P3V2JS8K3N" CACHE STRING "Apple Development team ID for the macOS app")
set(UNL_MACOS_SIGN_IDENTITY "" CACHE STRING "Apple Development certificate SHA-1, or - for an ad-hoc test build")

if(UNL_MACOS_SIGN_IDENTITY STREQUAL "-")
    set(unl_sign_identity "-")
else()
    execute_process(COMMAND /usr/bin/security find-identity -v -p codesigning
        OUTPUT_VARIABLE identities COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND /usr/bin/security find-certificate -a -c "Apple Development" -p
        OUTPUT_VARIABLE certificates ERROR_QUIET)
    string(REGEX MATCHALL "-----BEGIN CERTIFICATE-----[^-]+-----END CERTIFICATE-----" certificates "${certificates}")

    set(matching_identities "")
    foreach(certificate IN LISTS certificates)
        set(cert_file "${CMAKE_CURRENT_BINARY_DIR}/unl-signing-certificate.pem")
        file(WRITE "${cert_file}" "${certificate}\n")
        execute_process(COMMAND /usr/bin/openssl x509 -in "${cert_file}" -noout
            -subject -nameopt multiline -sha1 -fingerprint OUTPUT_VARIABLE cert_info COMMAND_ERROR_IS_FATAL ANY)
        file(REMOVE "${cert_file}")
        if(cert_info MATCHES "organizationalUnitName[ ]*=[ ]*${UNL_MACOS_SIGN_TEAM}[\r\n]"
                AND cert_info MATCHES "Fingerprint=([A-Fa-f0-9:]+)")
            string(REPLACE ":" "" fingerprint "${CMAKE_MATCH_1}")
            string(TOUPPER "${fingerprint}" fingerprint)
            if(identities MATCHES " ${fingerprint} " AND
                    (UNL_MACOS_SIGN_IDENTITY STREQUAL "" OR UNL_MACOS_SIGN_IDENTITY STREQUAL fingerprint))
                list(APPEND matching_identities "${fingerprint}")
            endif()
        endif()
    endforeach()
    list(REMOVE_DUPLICATES matching_identities)
    list(LENGTH matching_identities identity_count)
    if(NOT identity_count EQUAL 1)
        message(FATAL_ERROR
            "Expected one valid Apple Development identity for team ${UNL_MACOS_SIGN_TEAM}, found ${identity_count}. "
            "Set UNL_MACOS_SIGN_IDENTITY to its SHA-1, or to - for an ad-hoc test build.")
    endif()
    list(GET matching_identities 0 unl_sign_identity)
    message(STATUS "Signing Unleashing Cross with Apple Development team ${UNL_MACOS_SIGN_TEAM}")
endif()

# Use the resolved identity for all CMake generators after the bundle and its resources are ready.
set_target_properties(UnleashingCross PROPERTIES XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO)
add_custom_command(TARGET UnleashingCross POST_BUILD
    COMMAND /usr/bin/codesign --force --sign "${unl_sign_identity}" --timestamp=none "$<TARGET_BUNDLE_DIR:UnleashingCross>"
    COMMAND /usr/bin/codesign --verify --strict "$<TARGET_BUNDLE_DIR:UnleashingCross>"
    VERBATIM)

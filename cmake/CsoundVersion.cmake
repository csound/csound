set(CS_VERSION "7")
set(CS_SUBVER "1")
set(CS_PATCHLEVEL "0")
set(CS_RELEASE_VERSION "${CS_VERSION}.${CS_SUBVER}.${CS_PATCHLEVEL}")

# These names shipped in 7.0.0 and are part of the 7.x host and plugin ABI.
set(CS_ABI_VERSION "7.0")
# Last release that added public interfaces. Keep this value for a bug-fix release.
set(CS_MACHO_COMPATIBILITY_VERSION "7.1.0")

if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    if(DEFINED CSOUND_VERSION_HEADER)
        # The standalone Android NDK build also consumes the public version header.
        set(CS_PACKAGE_DATE_DEFINE "__DATE__")
        configure_file("${CMAKE_CURRENT_LIST_DIR}/../include/version.h.in" "${CSOUND_VERSION_HEADER}")
    else()
        execute_process(COMMAND "${CMAKE_COMMAND}" -E echo "${CS_RELEASE_VERSION}")
    endif()
endif()

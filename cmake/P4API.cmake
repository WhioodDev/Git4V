# Defines the INTERFACE target `p4api` (Perforce C++ API + OpenSSL + system libs).
#
# Inputs (cache variables):
#   P4API_ROOT       extracted API folder, containing include/p4 and lib/
#                    e.g. third_party/p4api/p4api-2026.1.3141402-vs2022_static
#   OPENSSL_ROOT     OpenSSL 3.x install matching the API (the 2026.1 API is built against
#                    OpenSSL 3.5). Must contain include/ and lib/libssl.lib + lib/libcrypto.lib.
#                    Easiest: vcpkg `openssl:x64-windows-static` ->
#                    <vcpkg>/installed/x64-windows-static
#   P4API_SCRIPT     STUB (default): libclient librpc libsupp libp4script_cstub
#                          (no client-side Extensions; nothing else needed)
#                    FULL: libclient librpc libsupp libp4script libp4script_c
#                          libp4script_curl libp4script_sqlite
#                    COMBINED: the all-in-one libp4api (what the API's sample Jamfile links)
#                    If STUB gives unresolved externals, try COMBINED, then FULL.
#   P4API_RUNTIME    MSVC runtime the API was built with. See below.
#
# ---- MSVC runtime (the classic Debug/Release CRT mismatch) ----------------------------
# The "p4api_vs20xx_static" zip is built with /MT (static release CRT). Everything linked
# into the same exe must use the SAME CRT, or you get LNK2038 "mismatch detected for
# 'RuntimeLibrary'" / LNK2005 duplicate CRT symbols:
#   p4api_vs20xx_static            -> MultiThreaded          (/MT)   [default]
#   p4api_vs20xx_static_vsdebug    -> MultiThreadedDebug     (/MTd)
#   p4api_vs20xx_dyn               -> MultiThreadedDLL       (/MD)
#   p4api_vs20xx_dyn_vsdebug       -> MultiThreadedDebugDLL  (/MDd)
# Because a Debug build of this project would normally use /MDd, we force the whole
# project (CMAKE_MSVC_RUNTIME_LIBRARY, i.e. imgui, core, tests and the exe) onto
# P4API_RUNTIME for ALL configurations. With the default static release API, Debug builds
# of GitP4 therefore also use /MT (fine for debugging our own code; P4API itself is
# release). For a fully debug CRT download the *_static_vsdebug zip and set
# -DP4API_RUNTIME=MultiThreadedDebug. OpenSSL must be built for the same CRT
# (vcpkg x64-windows-static = /MT release + /MTd debug libs under debug/lib).
# This file is include()d before the targets are created, so setting the CMAKE_ variable
# here applies to every target defined afterwards; targets created earlier (imgui,
# gitp4_core) are patched explicitly below.

set(P4API_ROOT "${P4API_ROOT}" CACHE PATH "Perforce C++ API root (contains include/p4 and lib)")
set(OPENSSL_ROOT "" CACHE PATH "OpenSSL 3.x root matching P4API (contains include/ and lib/libssl.lib, lib/libcrypto.lib)")
set(P4API_SCRIPT "STUB" CACHE STRING "P4API link set: STUB, FULL or COMBINED")
set_property(CACHE P4API_SCRIPT PROPERTY STRINGS STUB FULL COMBINED)
set(P4API_RUNTIME "MultiThreaded" CACHE STRING
    "MSVC runtime matching the P4API build: MultiThreaded (/MT, *_static), MultiThreadedDebug (/MTd, *_static_vsdebug), MultiThreadedDLL (/MD, *_dyn), MultiThreadedDebugDLL (/MDd, *_dyn_vsdebug)")
set_property(CACHE P4API_RUNTIME PROPERTY STRINGS MultiThreaded MultiThreadedDebug MultiThreadedDLL MultiThreadedDebugDLL)

# Resolve relative paths against the project root.
get_filename_component(P4API_ROOT "${P4API_ROOT}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")

if(NOT EXISTS "${P4API_ROOT}/include/p4/clientapi.h")
    message(FATAL_ERROR
        "P4API_ROOT='${P4API_ROOT}' does not contain include/p4/clientapi.h.\n"
        "Extract the Perforce C++ API zip (see src/p4/README-P4API.md) and point P4API_ROOT at the "
        "folder that contains include/ and lib/.")
endif()

if(WIN32)
    set(_p4_libsuffix ".lib")
    set(_p4_libprefix "")
else()
    set(_p4_libsuffix ".a")
    set(_p4_libprefix "")
endif()

# ---- P4API libraries --------------------------------------------------------------------
if(P4API_SCRIPT STREQUAL "COMBINED")
    set(_p4_names libp4api)
elseif(P4API_SCRIPT STREQUAL "FULL")
    set(_p4_names libclient librpc libsupp libp4script libp4script_c libp4script_curl libp4script_sqlite)
else()
    set(_p4_names libclient librpc libsupp libp4script_cstub)
endif()

set(_p4_libs "")
foreach(_n IN LISTS _p4_names)
    set(_f "${P4API_ROOT}/lib/${_p4_libprefix}${_n}${_p4_libsuffix}")
    if(EXISTS "${_f}")
        list(APPEND _p4_libs "${_f}")
    elseif(_n STREQUAL "libp4script_cstub" OR _n STREQUAL "libp4script_c" OR
           _n STREQUAL "libp4script_curl" OR _n STREQUAL "libp4script_sqlite" OR _n STREQUAL "libp4script")
        message(STATUS "P4API: ${_n} not found (older API?) - skipping")
    else()
        message(FATAL_ERROR "P4API: required library ${_f} not found (P4API_SCRIPT=${P4API_SCRIPT}).")
    endif()
endforeach()
message(STATUS "P4API: ${P4API_ROOT} (${P4API_SCRIPT}) -> ${_p4_libs}")

# ---- OpenSSL (not shipped with the API) ---------------------------------------------------
set(_ssl_hint_dirs "")
if(OPENSSL_ROOT)
    get_filename_component(OPENSSL_ROOT "${OPENSSL_ROOT}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    list(APPEND _ssl_hint_dirs "${OPENSSL_ROOT}/lib" "${OPENSSL_ROOT}/lib64" "${OPENSSL_ROOT}")
endif()
list(APPEND _ssl_hint_dirs "${P4API_ROOT}/lib")  # in case a future API bundles them

if(WIN32)
    set(_ssl_names libssl libssl_static ssleay32)
    set(_crypto_names libcrypto libcrypto_static libeay32)
else()
    set(_ssl_names libssl.a ssl)
    set(_crypto_names libcrypto.a crypto)
endif()
find_library(P4API_SSL_LIB NAMES ${_ssl_names} HINTS ${_ssl_hint_dirs} NO_DEFAULT_PATH)
find_library(P4API_CRYPTO_LIB NAMES ${_crypto_names} HINTS ${_ssl_hint_dirs} NO_DEFAULT_PATH)
if(NOT P4API_SSL_LIB OR NOT P4API_CRYPTO_LIB)
    message(FATAL_ERROR
        "OpenSSL static libraries not found (looked in: ${_ssl_hint_dirs}).\n"
        "The Perforce C++ API needs OpenSSL 3.x (this API was built against 3.5) and does not ship it.\n"
        "Install it, e.g. with vcpkg:\n"
        "    vcpkg install openssl:x64-windows-static\n"
        "and configure with\n"
        "    -DOPENSSL_ROOT=<vcpkg>/installed/x64-windows-static\n"
        "(the folder that contains lib/libssl.lib and lib/libcrypto.lib).")
endif()
message(STATUS "P4API: OpenSSL ${P4API_SSL_LIB} ${P4API_CRYPTO_LIB}")

# ---- target ---------------------------------------------------------------------------------
add_library(p4api INTERFACE)
# Headers are included as "clientapi.h" (include/p4 on the path). SYSTEM silences
# warnings coming from the API headers.
target_include_directories(p4api SYSTEM INTERFACE "${P4API_ROOT}/include/p4")
target_link_libraries(p4api INTERFACE ${_p4_libs} "${P4API_SSL_LIB}" "${P4API_CRYPTO_LIB}")

if(WIN32)
    # Defines from the API's Jamrules for NT builds; OS_NT changes types in the headers.
    target_compile_definitions(p4api INTERFACE OS_NT CASE_INSENSITIVE)
    target_link_libraries(p4api INTERFACE
        ws2_32 crypt32 advapi32 user32 gdi32 ole32 shell32 rpcrt4 secur32 bcrypt iphlpapi kernel32 oldnames)
elseif(APPLE)
    target_compile_definitions(p4api INTERFACE OS_MACOSX CASE_INSENSITIVE)
    target_link_libraries(p4api INTERFACE "-framework ApplicationServices" "-framework CoreFoundation"
        "-framework Foundation" "-framework Security")
else()
    target_compile_definitions(p4api INTERFACE OS_LINUX)
    find_package(Threads REQUIRED)
    target_link_libraries(p4api INTERFACE Threads::Threads dl)
endif()

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "${P4API_RUNTIME}")
    foreach(_t imgui gitp4_core)
        if(TARGET ${_t})
            set_property(TARGET ${_t} PROPERTY MSVC_RUNTIME_LIBRARY "${P4API_RUNTIME}")
        endif()
    endforeach()
    # Defensive: never let a /MD default library sneak in next to the /MT P4API.
    if(P4API_RUNTIME STREQUAL "MultiThreaded" OR P4API_RUNTIME STREQUAL "MultiThreadedDebug")
        target_link_options(p4api INTERFACE /NODEFAULTLIB:msvcrt.lib /NODEFAULTLIB:msvcrtd.lib)
    endif()
    message(STATUS "P4API: MSVC runtime forced to ${P4API_RUNTIME} for all targets")
endif()

cmake_minimum_required(VERSION 3.22)
project(tailremote_android C)

# The Android host: TailRemote's own web server, sessions and WebRTC engine (shared with the Linux
# host), with Android versions of everything that touches the screen, the encoder and the input.
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
add_compile_options(-include "${CMAKE_CURRENT_SOURCE_DIR}/tr_android_compat.h")
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
set(LINUX "${ROOT}/linux")
set(RTC "${ROOT}/tailrtc")
set(MBEDTLS "${RTC}/.deps/src/mbedtls-3.6.4")
if(NOT EXISTS "${MBEDTLS}/library/ssl_tls.c")
  # The version and checksum tailrtc/scripts/build_mbedtls_min.sh uses.
  message(STATUS "Downloading Mbed TLS 3.6.4")
  set(ARCHIVE "${RTC}/.deps/cache/mbedtls-3.6.4.tar.bz2")
  file(DOWNLOAD "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.4/mbedtls-3.6.4.tar.bz2"
    "${ARCHIVE}" EXPECTED_HASH SHA256=ec35b18a6c593cf98c3e30db8b98ff93e8940a8c4e690e66b41dfc011d678110)
  file(ARCHIVE_EXTRACT INPUT "${ARCHIVE}" DESTINATION "${RTC}/.deps/src")
endif()

file(GLOB MBEDTLS_SOURCES "${MBEDTLS}/library/*.c")
add_library(mbedtls_min STATIC ${MBEDTLS_SOURCES})
target_include_directories(mbedtls_min PUBLIC "${MBEDTLS}/include" "${RTC}/third_party" PRIVATE "${MBEDTLS}/library")
target_compile_definitions(mbedtls_min PUBLIC MBEDTLS_CONFIG_FILE="mbedtls_tailrtc_config.h")

file(GLOB RTC_SOURCES "${RTC}/src/*.c")
list(FILTER RTC_SOURCES EXCLUDE REGEX "(dtls_openssl|cng_alt|apple_alt)\\.c$")
add_library(tailrtc STATIC ${RTC_SOURCES})
target_include_directories(tailrtc PUBLIC "${RTC}/include" PRIVATE "${RTC}/src")
target_link_libraries(tailrtc PUBLIC mbedtls_min m)

set(HOST_SOURCES
  "${LINUX}/src/tailhttp/tailhttp.c"
  "${LINUX}/src/tailhttp/tailhttp_request.c"
  "${LINUX}/src/tailhttp/tailhttp_response.c"
  "${LINUX}/src/tr_json.c"
  "${LINUX}/src/tr_settings.c"
  "${LINUX}/src/transfer/tr_transfer.c"
  "${LINUX}/src/transfer/tr_transfer_clipboard.c"
  "${LINUX}/src/mdns/tr_mdns.c"
  "${LINUX}/src/host/tr_host.c"
  "${LINUX}/src/host/tr_host_http.c"
  "${LINUX}/src/host/tr_host_status.c"
  "${LINUX}/src/host/tr_host_media.c"
  "${LINUX}/src/host/tr_host_offer.c"
  "${LINUX}/src/host/tr_host_sessions.c"
  "${LINUX}/src/host/tr_host_transfer.c"
  "${LINUX}/src/host/tr_host_clipboard.c"
  "${ROOT}/shared/TailOpus.c"
)
file(GLOB ANDROID_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/*.c")
add_library(tailremote SHARED ${HOST_SOURCES} ${ANDROID_SOURCES})
target_include_directories(tailremote PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${LINUX}/include" "${LINUX}/src" "${LINUX}/src/host" "${ROOT}/shared")
target_compile_definitions(tailremote PRIVATE _GNU_SOURCE TAILREMOTE_NO_UPDATES=1 TAILREMOTE_VERSION="${TAILREMOTE_VERSION}")
target_compile_options(tailremote PRIVATE -Wall -Wextra -Werror -fvisibility=hidden)
target_link_options(tailremote PRIVATE -Wl,--gc-sections -Wl,-z,max-page-size=16384 -Wl,--no-undefined)
target_link_libraries(tailremote PRIVATE tailrtc mediandk android EGL GLESv2 log m)

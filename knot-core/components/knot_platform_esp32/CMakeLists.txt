# The ESP32 chip backend: the port implementation below `knot_core`, plus the
# chip's drivers. This component knows the IDF; the core does not.
#
# The board project chooses this component by `IDF_TARGET`. The platform's own
# sources are private; the board links it, and the core calls the port through
# the symbols the linker resolves.

set(KNOT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../..")
file(GLOB PLATFORM_SRC "${KNOT_ROOT}/platform/esp32/*.c")
set(ABSENT_SRC "")

# The three peripherals a board may simply not have: the driver is replaced by
# a backend that answers "not here", and every layer above reads that answer
# instead of branching on a board's name.
macro(knot_absent option source)
    if(NOT CONFIG_${option})
        list(REMOVE_ITEM PLATFORM_SRC "${KNOT_ROOT}/platform/esp32/${source}.c")
        list(APPEND ABSENT_SRC "${KNOT_ROOT}/platform/absent/${source}.c")
    endif()
endmacro()

knot_absent(KNOT_USB_STORAGE usb_storage)
knot_absent(KNOT_MIC mic)
knot_absent(KNOT_SPEAKER speaker)

# The audio arena is the player's and the recorder's blocks, and it is 29 KB of
# internal RAM. A board with neither device has nothing to put in it - and a board
# that turned both off because the speech path above them did not fit is exactly
# the one that needs the RAM back. The absent backend answers NULL, the same way a
# full arena does.
if(NOT CONFIG_KNOT_MIC AND NOT CONFIG_KNOT_SPEAKER)
    list(REMOVE_ITEM PLATFORM_SRC "${KNOT_ROOT}/platform/esp32/audio_mem.c")
    list(APPEND ABSENT_SRC "${KNOT_ROOT}/platform/absent/audio_mem.c")
endif()

# The card is the same driver on both chips, so it has one implementation under
# `platform/esp_common`; a board without a slot swaps in the absent backend and
# the shared file is not compiled at all.
list(APPEND PLATFORM_SRC "${KNOT_ROOT}/platform/esp_common/sdcard.c")
if(NOT CONFIG_KNOT_SD)
    list(REMOVE_ITEM PLATFORM_SRC "${KNOT_ROOT}/platform/esp_common/sdcard.c")
    list(APPEND ABSENT_SRC "${KNOT_ROOT}/platform/absent/sdcard.c")
endif()

# The camera is a board's own driver, so there is no chip backend to replace:
# with the option off, the absent file is simply linked in its place.
knot_absent(KNOT_CAMERA camera)

idf_component_register(
    SRCS ${PLATFORM_SRC} ${ABSENT_SRC}
    PRIV_INCLUDE_DIRS
        "${KNOT_ROOT}/platform/esp32"
        # The backend frames the journal's records itself; that format is a
        # private core header on purpose (a board never writes one). The
        # backend is allowed to read it; the board is not, because it does not
        # get this include path.
        "${KNOT_ROOT}/src"
    REQUIRES
        knot_core knot_board
        mbedtls esp_wifi esp_netif lwip nvs_flash littlefs fatfs sdmmc driver
        esp_timer app_update esp_websocket_client tcp_transport
    WHOLE_ARCHIVE
)

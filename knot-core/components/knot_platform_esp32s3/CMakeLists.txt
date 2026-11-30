# The ESP32-S3 chip backend. Same contract as knot_platform_esp32; the drivers
# under platform/esp32s3 are what differ (I2S audio, S3 peripherals, PSRAM
# accounting).

set(KNOT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../..")
file(GLOB PLATFORM_SRC "${KNOT_ROOT}/platform/esp32s3/*.c")
set(ABSENT_SRC "")

macro(knot_absent option source)
    if(NOT CONFIG_${option})
        list(REMOVE_ITEM PLATFORM_SRC "${KNOT_ROOT}/platform/esp32s3/${source}.c")
        list(APPEND ABSENT_SRC "${KNOT_ROOT}/platform/absent/${source}.c")
    endif()
endmacro()

knot_absent(KNOT_USB_STORAGE usb_storage)

# The USB face needs the device stack only when it exists: a board that leaves
# `KNOT_USB_STORAGE` off links the absent backend and never names the component.
#
# The dependency is attached as a target rather than through `REQUIRES`, because a
# managed component's name does not resolve there - its include dirs never reach
# this component's sources, and the face fails to compile while the library is
# perfectly well in the build.
set(KNOT_USB_LIBS "")
if(CONFIG_KNOT_USB_STORAGE)
    set(KNOT_USB_LIBS idf::espressif__esp_tinyusb)
endif()
knot_absent(KNOT_MIC mic)
knot_absent(KNOT_SPEAKER speaker)

# The audio arena is the player's and the recorder's blocks, and it is 29 KB of
# internal RAM. A board with neither device has nothing to put in it - and a board
# that turned both off because the speech path above them did not fit is exactly
# the one that needs the RAM back. The absent backend answers NULL, the same way a
# full arena does.
if(NOT CONFIG_KNOT_MIC AND NOT CONFIG_KNOT_SPEAKER)
    list(REMOVE_ITEM PLATFORM_SRC "${KNOT_ROOT}/platform/esp32s3/audio_mem.c")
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

# See knot_platform_esp32: a board supplies the camera port, so the absent file
# is the whole backend when the option is off.
knot_absent(KNOT_CAMERA camera)

idf_component_register(
    SRCS ${PLATFORM_SRC} ${ABSENT_SRC}
    PRIV_INCLUDE_DIRS
        "${KNOT_ROOT}/platform/esp32s3"
        # The card's handle crosses to the USB driver; that header is the chip
        # backends' own, not a contract a board gets.
        "${KNOT_ROOT}/platform/esp_common"
        # See knot_platform_esp32: the record frame is a private core header the
        # backend reads, not a contract a board gets.
        "${KNOT_ROOT}/src"
    REQUIRES
        knot_core knot_board
        mbedtls esp_wifi esp_netif lwip nvs_flash littlefs fatfs sdmmc driver
        esp_timer app_update esp_websocket_client esp-sr tcp_transport
    WHOLE_ARCHIVE
)

if(KNOT_USB_LIBS)
    target_link_libraries(${COMPONENT_LIB} PRIVATE ${KNOT_USB_LIBS})
endif()

# audio_i2s.c fills the channel's DMA fields before the driver allocates them.
# Those fields are in the driver's private header, which is not on the public
# include path.
idf_component_get_property(i2s_dir esp_driver_i2s COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE "${i2s_dir}")

# See platform/esp32s3/ws_stack.c. The socket task is created inside the
# WebSocket component, so the stack move is a link wrap rather than a call
# this component can edit.
target_link_options(${COMPONENT_LIB} INTERFACE
    "LINKER:--wrap=xTaskCreatePinnedToCore"
    "LINKER:--wrap=vTaskDelete")

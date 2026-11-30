# The K10's app component: boot, console rows, board rows, panel, I2C devices
# and the board's prompt seeds.
#
# The chip backend is `knot_platform_esp32s3`; the agent is `knot_core`. Both
# are linked here; the whole-archive on this component and on the platform is
# what lets the core call the port without a link-order trick.

set(KNOT_ROOT "${CMAKE_SOURCE_DIR}/../../knot-core")
set(SEED_C "${CMAKE_CURRENT_BINARY_DIR}/seed_data.c")
file(GLOB SKILL_SEEDS "${KNOT_ROOT}/seeds/skills/*/SKILL.md")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    add_custom_command(
        OUTPUT ${SEED_C}
        COMMAND python3 ${KNOT_ROOT}/tools/embed-seeds.py ${SEED_C}
                --hardware ${CMAKE_SOURCE_DIR}/seeds/prompt/env.md
        DEPENDS ${KNOT_ROOT}/tools/embed-seeds.py
                ${KNOT_ROOT}/seeds/prompt/SOUL.md
                ${KNOT_ROOT}/seeds/prompt/AGENTS.md
                ${KNOT_ROOT}/seeds/prompt/USER.md
                ${KNOT_ROOT}/seeds/prompt/env.md
                ${KNOT_ROOT}/seeds/prompt/skills.md
                ${KNOT_ROOT}/seeds/prompt/tools.md
                ${CMAKE_SOURCE_DIR}/seeds/prompt/env.md
                ${SKILL_SEEDS}
        VERBATIM)
endif()

set(BOARD_SRCS
    "main.c" "board_tools.c" "board_settings.c" "board_json.c" "display.c"
    "board_i2c.c" "xl9535.c" "aht20.c" "agentlog.c" "boot_switch.c")

# The setup hotspot is the board's own product, not the station's: it is the
# fallback when no network answered. Its page is embedded from this directory,
# so the HTML is edited as HTML rather than as an escaped C string.
set(BOARD_EMBED "")
if(CONFIG_KNOT_WIFI_AP)
    list(APPEND BOARD_SRCS "wifi_ap.c")
    list(APPEND BOARD_EMBED "wifi_setup.html")
endif()

# BLE provisioning is the provisioning image's transport: it runs Espressif's
# `wifi_provisioning` component over the BLE scheme (protocomm + GATT), so the
# official ESP BLE Prov app provisions the board out of the box.
#
# `wifi_provisioning` is REQUIRED unconditionally, NOT behind `if(CONFIG_KNOT_BLE_PROV)`:
# IDF resolves a component's dependency graph during the early-expansion pass,
# where every `CONFIG_*` symbol is still empty. A conditional `REQUIRES` is thus
# invisible in that pass and the dependency never enters the build. The
# component itself guards the BLE half - its `scheme_ble.c` is only compiled
# when `CONFIG_BT_ENABLED`, so the agent image (BT off) links the manager but no
# Bluetooth stack, and the link editor discards the unused manager code.
set(KNOT_BLE_REQUIRES wifi_provisioning)
if(CONFIG_KNOT_BLE_PROV)
    # The QR code on the pairing face, and the board builder that turns the
    # provisioning payload into its module matrix: linked only into the
    # provisioning image.
    list(APPEND BOARD_SRCS "ble_prov.c" "qr_prov.c" "qrcodegen/qrcodegen.c")
endif()

# The chat page is the core's, and this board is the one that serves it: the
# HTML is embedded by the board so the core carries no asset, and a second board
# that enables KNOT_WEB embeds the same file.
if(CONFIG_KNOT_WEB)
    list(APPEND BOARD_SRCS "web.c" "board_gate.c")
    list(APPEND BOARD_EMBED "${KNOT_ROOT}/web/chat.html" "${KNOT_ROOT}/web/about.html" "${KNOT_ROOT}/web/persona.html" "${KNOT_ROOT}/web/settings.html" "${KNOT_ROOT}/web/sys.html")
endif()
# The debug pages watch the speech path while it is being built, not to talk to
# the agent: embedded only when KNOT_WEB_DEBUG asks for them, so a shipped board
# carries neither the pages nor their routes.
if(CONFIG_KNOT_WEB_DEBUG)
    list(APPEND BOARD_EMBED "${KNOT_ROOT}/web/asr.html" "${KNOT_ROOT}/web/tts.html")
endif()

# The camera is the board's optional peripheral: `KNOT_CAMERA` says whether the
# core offers a look, and this file is what answers it. Off, the core links its
# absent backend and no camera driver enters the image.
set(KNOT_CAMERA_REQUIRES "")
if(CONFIG_KNOT_CAMERA)
    list(APPEND BOARD_SRCS "camera.c")
    set(KNOT_CAMERA_REQUIRES esp32-camera)
endif()


idf_component_register(
    SRCS ${BOARD_SRCS} ${SEED_C}
    INCLUDE_DIRS "."
    WHOLE_ARCHIVE
    EMBED_TXTFILES ${BOARD_EMBED}
    REQUIRES
        knot_core knot_platform_esp32s3 app_update esp_partition
        esp_lcd esp_http_server esp_mm
        ${KNOT_CAMERA_REQUIRES}
        ${KNOT_BLE_REQUIRES}
)

# esp32-camera's SCCB file speaks the legacy I2C driver; the board's sensors and
# expander use the new `i2c_master` bus. The wraps below turn the camera's SCCB
# calls into calls on that bus, so one driver owns the pins. The definitions
# live in `camera.c`; a build without the camera carries neither.
if(CONFIG_KNOT_CAMERA)
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=SCCB_Init"
        "-Wl,--wrap=SCCB_Use_Port"
        "-Wl,--wrap=SCCB_Probe"
        "-Wl,--wrap=SCCB_Deinit"
        "-Wl,--wrap=SCCB_Read"
        "-Wl,--wrap=SCCB_Write"
        "-Wl,--wrap=SCCB_Read16"
        "-Wl,--wrap=SCCB_Write16"
        "-Wl,--wrap=SCCB_Read_Addr16_Val16"
        "-Wl,--wrap=SCCB_Write_Addr16_Val16"
    )
endif()

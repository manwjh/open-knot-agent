# The core, as an ESP-IDF component: the agent and its tool bodies, and nothing
# below the port contract.
#
# A board project reaches this through EXTRA_COMPONENT_DIRS and says
# `REQUIRES knot_core knot_platform_<chip>`. The core owns what every board
# would write the same way; the platform owns the chip; the board owns the
# product. The only thing this component requires from a board is the facts in
# `knot_board_config.h`, because the prompt, the view and the canvas need to
# know the shape of the glass before anything runs.

set(KNOT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../..")

# Resolved at configure time, so a file added to the core needs one
# `idf.py reconfigure`. Until then the link fails on that file's first symbol,
# which is a loud failure but an easy one to misread: CONFIGURE_DEPENDS is not an
# option here, because the build re-includes this file in script mode, where it
# is rejected.
file(GLOB_RECURSE CORE_SRC "${KNOT_ROOT}/src/*.c")
list(FILTER CORE_SRC EXCLUDE REGEX "/src/canvas/thorvg\\.c$")
set(CANVAS_REQUIRES "")
if(CONFIG_KNOT_CANVAS_THORVG)
    list(APPEND CORE_SRC "${KNOT_ROOT}/src/canvas/thorvg.c")
    set(CANVAS_REQUIRES espressif__thorvg)
endif()

# The screen is a build option, and the font is 130 KB of tables: a headless
# image compiles one no-op file in place of the whole view rather than carrying
# a module that can never draw.
list(FILTER CORE_SRC EXCLUDE REGEX "/src/view/")
if(CONFIG_KNOT_DISPLAY)
    file(GLOB VIEW_SRC "${KNOT_ROOT}/src/view/*.c")
    list(FILTER VIEW_SRC EXCLUDE REGEX "/src/view/none\\.c$")
else()
    set(VIEW_SRC "${KNOT_ROOT}/src/view/none.c")
endif()

# The camera is the same kind of choice one layer up: the request buffers are
# worth nothing on a board with no sensor, and the option says which file is the
# backend. `none.c` keeps the row linkable without its buffers.
list(FILTER CORE_SRC EXCLUDE REGEX "/src/vision/")
if(CONFIG_KNOT_CAMERA)
    file(GLOB VISION_SRC "${KNOT_ROOT}/src/vision/*.c")
    list(FILTER VISION_SRC EXCLUDE REGEX "/src/vision/none\\.c$")
else()
    set(VISION_SRC "${KNOT_ROOT}/src/vision/none.c")
endif()

# The speech path is the largest group of buffers a board can do without: a
# recording's take, a synthesis reply, a meeting's transcript, and the identity
# free request that carries both. Off, each of the six modules is replaced by
# its absent backend - `none.c` beside it, answering the whole header - and every
# call site above stays as it is. That is the same trade the panel and the camera
# make, for the same reason: a board decides this once, at build time.
set(SPEECH_SRC "")
foreach(speech asr voice transform meeting tts translate)
    list(FILTER CORE_SRC EXCLUDE REGEX "/src/${speech}/")
    if(CONFIG_KNOT_SPEECH)
        file(GLOB ONE_SRC "${KNOT_ROOT}/src/${speech}/*.c")
        list(FILTER ONE_SRC EXCLUDE REGEX "/src/${speech}/none\\.c$")
    else()
        set(ONE_SRC "${KNOT_ROOT}/src/${speech}/none.c")
    endif()
    list(APPEND SPEECH_SRC ${ONE_SRC})
endforeach()

# The include list is the boundary a board sees: `include/` and `port/include/`
# are the contract, and every header a board compiles against lives in one of
# them. `src/` is private to this component, so a board file that reaches into
# the core's own directory stops the board's build instead of being noticed in
# review.
idf_component_register(
    SRCS ${CORE_SRC} ${VIEW_SRC} ${VISION_SRC} ${SPEECH_SRC}
    INCLUDE_DIRS
        "${KNOT_ROOT}/include"
        "${KNOT_ROOT}/port/include"
    PRIV_INCLUDE_DIRS
        "${KNOT_ROOT}/src"
    REQUIRES
        knot_board
    PRIV_REQUIRES
        ${CANVAS_REQUIRES}
)

idf_component_get_property(knot_core_lib knot_core COMPONENT_LIB)
if(CONFIG_KNOT_CANVAS_THORVG)
    target_compile_definitions(${knot_core_lib} PRIVATE KNOT_CANVAS_THORVG=1)
    target_link_libraries(${knot_core_lib} PRIVATE idf::espressif__thorvg)
endif()

# The vision settings are part of the camera shape: a board that cannot look
# should not carry half a kilobyte of endpoint slots it has no key for. The
# module is selected above; this is the same choice for the table it reads.
if(CONFIG_KNOT_CAMERA)
    target_compile_definitions(${knot_core_lib} PRIVATE KNOT_CAMERA=1)
endif()

# The setup face is 200 bytes of session state and a screen of copy. A board
# whose DRAM is already at its edge leaves the face out; the K10 opens it. The
# header reads this definition, not a generated sdkconfig, so the host view suite
# and the firmware make the same decision the same way.
if(CONFIG_KNOT_VIEW_SETUP)
    target_compile_definitions(${knot_core_lib} PRIVATE KNOT_FACE_SETUP=1)
else()
    target_compile_definitions(${knot_core_lib} PRIVATE KNOT_FACE_SETUP=0)
endif()

# The speech path's files are chosen above; this is the same choice for the one
# place a table has to know it. The tool table offers `voice` only when the
# modules behind it exist, and a row pointing at an absent backend would be a
# tool that can only fail.
if(CONFIG_KNOT_SPEECH)
    target_compile_definitions(${knot_core_lib} PRIVATE KNOT_SPEECH=1)
else()
    target_compile_definitions(${knot_core_lib} PRIVATE KNOT_SPEECH=0)
endif()

target_compile_options(${knot_core_lib} PRIVATE
    -Werror
    -Wshadow
    -Wcast-align
    -Wstrict-prototypes
    -Wmissing-prototypes
)

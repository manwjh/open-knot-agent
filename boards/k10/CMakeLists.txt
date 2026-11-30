cmake_minimum_required(VERSION 3.16)

# The board project, and the core as the component it is: the same `knot_core`
# a second board would add, reached the same way. Listing it here rather than
# compiling its files into this project is what makes the boundary real - a
# build fails the moment the core reaches for something only this board has.
set(KNOT_CORE ${CMAKE_CURRENT_LIST_DIR}/../../knot-core)
set(EXTRA_COMPONENT_DIRS
    "${KNOT_CORE}/components"
    "${CMAKE_CURRENT_LIST_DIR}/components")

# Only the S3 backend is built for this board.
set(EXCLUDE_COMPONENTS "knot_platform_esp32")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(knot_k10)

# Patches stay in the board tree and apply to freshly fetched components. The
# forward dry-run applies an untouched tree; the reverse dry-run accepts one
# already patched by an earlier configure.
function(k10_component_patch component source_subdir patch_name)
    idf_component_get_property(component_dir ${component} COMPONENT_DIR)
    set(patch_file ${CMAKE_CURRENT_LIST_DIR}/patches/${patch_name})
    execute_process(
        COMMAND patch -N -C -p1 -i ${patch_file}
        WORKING_DIRECTORY ${component_dir}/${source_subdir}
        RESULT_VARIABLE patch_needed
        OUTPUT_QUIET ERROR_QUIET)
    if(patch_needed EQUAL 0)
        execute_process(
            COMMAND patch -N -p1 -i ${patch_file}
            WORKING_DIRECTORY ${component_dir}/${source_subdir}
            RESULT_VARIABLE patch_result
            OUTPUT_QUIET)
        if(NOT patch_result EQUAL 0)
            message(FATAL_ERROR "Could not apply ${patch_name}")
        endif()
    else()
        execute_process(
            COMMAND patch -R -C -p1 -i ${patch_file}
            WORKING_DIRECTORY ${component_dir}/${source_subdir}
            RESULT_VARIABLE patch_applied
            OUTPUT_QUIET ERROR_QUIET)
        if(NOT patch_applied EQUAL 0)
            message(FATAL_ERROR "${patch_name} does not match ${component}")
        endif()
    endif()
endfunction()

k10_component_patch(espressif__thorvg thorvg thorvg-1.1.2-no-threads.patch)
k10_component_patch(espressif__esp32-camera . esp32-camera-2.0.16-psram-dma-option.patch)
k10_component_patch(espressif__esp32-camera . esp32-camera-2.0.16-dma-budget.patch)

# Factory LittleFS image for `knotfs` — not part of default `idf.py flash`, so field
# firmware updates do not wipe the volume. Flash with `idf.py knotfs-flash` or
# `python3 ../../knot-core/tools/device-flash.py knotfs flash`.
set(KNOTFS_FACTORY ${CMAKE_BINARY_DIR}/knotfs-factory)

add_custom_command(
    OUTPUT ${KNOTFS_FACTORY}/.volume
    COMMAND ${PYTHON} ${KNOT_CORE}/tools/device-flash.py knotfs stage ${KNOTFS_FACTORY}
    DEPENDS ${KNOT_CORE}/tools/device-flash.py
            ${KNOT_CORE}/tools/knotlib/factory_volume.py
            ${KNOT_CORE}/tools/knotlib/prompt_parts.py
    VERBATIM)

add_custom_target(knotfs_factory_stage DEPENDS ${KNOTFS_FACTORY}/.volume)

littlefs_create_partition_image(knotfs ${KNOTFS_FACTORY} DEPENDS knotfs_factory_stage)

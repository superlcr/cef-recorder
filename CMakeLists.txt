# Copyright (c) 2024 Bilibili. All rights reserved.
# CEF Off-Screen Deterministic Recorder

cmake_minimum_required(VERSION 3.21)

project(cef-recorder)

# Use folders in the resulting project files.
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# Disable sandbox (required for file:// access and simplified deployment)
set(USE_SANDBOX OFF)

# CEF configuration
set(CEF_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third-party/cef")
set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${CEF_ROOT}/cmake")

# Find CEF
find_package(CEF REQUIRED)

# Include the libcef_dll_wrapper target
add_subdirectory(${CEF_LIBCEF_DLL_WRAPPER_PATH} libcef_dll_wrapper)

# Include nlohmann JSON library
add_subdirectory(third-party/nlohmann)

# Find FFmpeg using pkg-config
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBAV REQUIRED IMPORTED_TARGET
    libavcodec
    libavformat
    libavutil
    libswscale
)

# Determine the target output directory
SET_CEF_TARGET_OUT_DIR()

#
# Source files
#

set(CEF_RECORDER_SRCS
    src/main.cc
    src/app/recorder_app.h
    src/app/recorder_app.cc
    src/app/recorder_client.h
    src/app/recorder_client.cc
    src/browser/virtual_time_controller.h
    src/browser/virtual_time_controller.cc
    src/encoder/video_encoder_interface.h
    src/encoder/ffmpeg_encoder.h
    src/encoder/ffmpeg_encoder.cc
    src/utils/cdp_messages.h
)

set(CEF_RECORDER_SRCS_MAC
    src/app/recorder_app_mac.mm
)

# Helper process sources (minimal)
set(CEF_RECORDER_HELPER_SRCS
    src/main_helper.cc
    src/app/recorder_app_helper.h
    src/app/recorder_app_helper.cc
)

set(CEF_RECORDER_HELPER_SRCS_MAC
    src/app/recorder_app_mac.mm
)

APPEND_PLATFORM_SOURCES(CEF_RECORDER_SRCS)
APPEND_PLATFORM_SOURCES(CEF_RECORDER_HELPER_SRCS)

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES ${CEF_RECORDER_SRCS})

#
# Mac OS X App Bundle configuration
#

if(OS_MAC)
    set(CEF_RECORDER_OUTPUT_NAME "cef-recorder")

    # App bundle info
    set(CEF_RECORDER_BUNDLE_ID "com.bilibili.cef-recorder")
    set(CEF_RECORDER_BUNDLE_NAME "${CEF_RECORDER_OUTPUT_NAME}")

    # Helper suffixes (GPU, Renderer, Plugin, Alerts)
    set(CEF_HELPER_APP_SUFFIXES
        "::"
        " (Alerts):_alerts:.alerts"
        " (GPU):_gpu:.gpu"
        " (Plugin):_plugin:.plugin"
        " (Renderer):_renderer:.renderer"
    )

    # Create main executable
    add_executable(${CEF_RECORDER_OUTPUT_NAME} MACOSX_BUNDLE ${CEF_RECORDER_SRCS})

    SET_EXECUTABLE_TARGET_PROPERTIES(${CEF_RECORDER_OUTPUT_NAME})

    # Enable exceptions for our code (needed for FFmpeg error handling)
    target_compile_options(${CEF_RECORDER_OUTPUT_NAME} PRIVATE -fexceptions)

    target_link_libraries(${CEF_RECORDER_OUTPUT_NAME}
        libcef_dll_wrapper
        nlohmann
        PkgConfig::LIBAV
        ${CEF_STANDARD_LIBS}
    )

    target_include_directories(${CEF_RECORDER_OUTPUT_NAME} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )

    # Set bundle properties
    set_target_properties(${CEF_RECORDER_OUTPUT_NAME} PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/resources/mac/Info.plist"
        MACOSX_BUNDLE_BUNDLE_NAME "${CEF_RECORDER_BUNDLE_NAME}"
        MACOSX_BUNDLE_GUI_IDENTIFIER "${CEF_RECORDER_BUNDLE_ID}"
        OUTPUT_NAME "${CEF_RECORDER_OUTPUT_NAME}"
    )

    # App bundle output path
    set(CEF_APP "${CEF_TARGET_OUT_DIR}/${CEF_RECORDER_OUTPUT_NAME}.app")

    # Copy CEF framework into app bundle
    COPY_MAC_FRAMEWORK(${CEF_RECORDER_OUTPUT_NAME} "${CEF_BINARY_DIR}" "${CEF_APP}")

    # Create helper apps
    foreach(_suffix_list ${CEF_HELPER_APP_SUFFIXES})
        # Parse suffix list
        string(REPLACE ":" ";" _suffix_list ${_suffix_list})
        list(GET _suffix_list 0 _name_suffix)
        list(GET _suffix_list 1 _target_suffix)
        list(GET _suffix_list 2 _plist_suffix)

        set(_helper_target "${CEF_RECORDER_OUTPUT_NAME}_helper${_target_suffix}")
        set(_helper_output_name "${CEF_RECORDER_OUTPUT_NAME} Helper${_name_suffix}")
        set(_helper_bundle_id "${CEF_RECORDER_BUNDLE_ID}.helper${_plist_suffix}")

        # Create helper executable (using minimal helper sources)
        add_executable(${_helper_target} MACOSX_BUNDLE ${CEF_RECORDER_HELPER_SRCS})

        SET_EXECUTABLE_TARGET_PROPERTIES(${_helper_target})

        target_compile_options(${_helper_target} PRIVATE -fexceptions)

        target_link_libraries(${_helper_target}
            libcef_dll_wrapper
            ${CEF_STANDARD_LIBS}
        )

        target_include_directories(${_helper_target} PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
        )

        # Set helper bundle properties
        set_target_properties(${_helper_target} PROPERTIES
            MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/resources/mac/Info-helper${_plist_suffix}.plist"
            MACOSX_BUNDLE_BUNDLE_NAME "${_helper_output_name}"
            MACOSX_BUNDLE_GUI_IDENTIFIER "${_helper_bundle_id}"
            OUTPUT_NAME "${_helper_output_name}"
        )

        # Copy helper into app bundle Frameworks directory
        set(_helper_app "${CEF_TARGET_OUT_DIR}/${_helper_output_name}.app")
        add_custom_command(
            TARGET ${CEF_RECORDER_OUTPUT_NAME}
            POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${_helper_app}"
                    "${CEF_APP}/Contents/Frameworks/${_helper_output_name}.app"
            VERBATIM
        )

        # Add dependency
        add_dependencies(${CEF_RECORDER_OUTPUT_NAME} ${_helper_target})
    endforeach()

endif()

# Display CEF configuration
PRINT_CEF_CONFIG()

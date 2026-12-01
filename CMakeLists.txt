# Copyright (C) 2026 UbiBot Co., Ltd.
# SPDX-License-Identifier: LGPL-3.0-only

cmake_minimum_required(VERSION 3.21)


project(UbiBotSerialAssistant
    VERSION 0.9.3.1
    DESCRIPTION "UbiBot Serial Assistant"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 6.7 REQUIRED COMPONENTS Widgets Svg SerialPort Network LinguistTools Test)

# One line, so a build log always says which Qt and which compiler it actually
# resolved -- this project's build tree has been configured with a MinGW
# compiler next to an MSVC Qt prefix in CMAKE_PREFIX_PATH before, and "which
# Qt did it pick" is the first thing to know when every translation unit
# starts failing at once.
message(STATUS "UbiBot: Qt ${Qt6_VERSION} (${Qt6_DIR}) with ${CMAKE_CXX_COMPILER_ID} "
               "${CMAKE_CXX_COMPILER_VERSION} at ${CMAKE_CXX_COMPILER}")

qt_standard_project_setup(REQUIRES 6.7)

# Fluent-style widget library (vendored, MIT) -- see third_party/qlight/CMakeLists.txt.
add_subdirectory(third_party/qlight)
# QWindowKit (pulled in by QLight for the title bar) links Qt's private modules; since
# Qt 6.9 those are separate packages that must also be visible at this level.
# QUIET: older Qt versions don't have them as separate packages at all.
set(QT_NO_PRIVATE_MODULE_WARNING ON)
find_package(Qt6 QUIET COMPONENTS CorePrivate GuiPrivate WidgetsPrivate)

qt_add_executable(UbiBotSerialAssistant
    WIN32 MACOSX_BUNDLE
    src/main.cpp
    src/core/language_manager.h
    src/core/language_manager.cpp
    src/core/device_library.h
    src/core/device_library.cpp
    src/core/device_library_update_client.h
    src/core/device_library_update_client.cpp
    src/core/software_update_client.h
    src/core/software_update_client.cpp
    src/core/self_update_installer.h
    src/core/self_update_installer.cpp
    src/core/driver_check.h
    src/core/driver_check.cpp
    src/core/env_config.h
    src/core/env_config.cpp
    src/core/ansi_text.h
    src/core/ansi_text.cpp
    src/core/hex_text.h
    src/core/hex_text.cpp
    src/core/crc16.h
    src/core/crc16.cpp
    src/core/batch_command.h
    src/core/log_entry.h
    src/core/log_manager.h
    src/core/log_manager.cpp
    src/core/rx_line_buffer.h
    src/core/rx_line_buffer.cpp
    src/core/log_path.h
    src/core/log_path.cpp
    src/core/serial_manager.h
    src/core/serial_manager.cpp
    src/core/settings_store.h
    src/core/settings_store.cpp
    src/models/log_list_model.h
    src/models/log_list_model.cpp
    src/models/command_list_model.h
    src/models/command_list_model.cpp
    src/models/command_history_model.h
    src/models/command_history_model.cpp
    src/models/batch_command_model.h
    src/models/batch_command_model.cpp
    src/models/port_list_model.h
    src/models/port_list_model.cpp
    src/app/app_controller.h
    src/app/app_controller.cpp
    src/app/serial_options.h
    src/app/serial_options.cpp
    src/ui/ui_common.h
    src/ui/ui_common.cpp
    src/ui/app_dialog.h
    src/ui/app_dialog.cpp
    src/ui/data_monitor_view.h
    src/ui/data_monitor_view.cpp
    src/ui/serial_settings_panel.h
    src/ui/serial_settings_panel.cpp
    src/ui/command_library_panel.h
    src/ui/command_library_panel.cpp
    src/ui/command_params_panel.h
    src/ui/command_params_panel.cpp
    src/ui/template_dialog.h
    src/ui/template_dialog.cpp
    src/ui/batch_dialogs.h
    src/ui/batch_dialogs.cpp
    src/ui/misc_dialogs.h
    src/ui/misc_dialogs.cpp
    src/ui/settings_dialog.h
    src/ui/settings_dialog.cpp
    src/ui/main_view.h
    src/ui/main_view.cpp
    src/ui/main_window.h
    src/ui/main_window.cpp
)

target_include_directories(UbiBotSerialAssistant PRIVATE
    src
    src/core
    src/models
    src/app
)

target_link_libraries(UbiBotSerialAssistant PRIVATE
    Qt6::Widgets
    Qt6::SerialPort
    Qt6::Network
    QLight::Widgets
)

# No .ui files; AUTOUIC would otherwise mistake the "ui/ui_*.h" headers for
# generated uic output.
set_target_properties(UbiBotSerialAssistant PROPERTIES AUTOUIC OFF)

# Warnings on for the first-party sources only -- third_party/qlight builds
# with its own flags. Qt and QLight headers are angle includes; MSVC's
# /external:W0 keeps them out of the report so only our own code shows up.
if(MSVC)
    target_compile_options(UbiBotSerialAssistant PRIVATE /utf-8 /W4 /permissive- /external:anglebrackets
                           /external:W0)
else()
    target_compile_options(UbiBotSerialAssistant PRIVATE -Wall -Wextra)
endif()

target_sources(UbiBotSerialAssistant PRIVATE
    resources/resources.qrc
)

set_target_properties(UbiBotSerialAssistant PROPERTIES
    WIN32_EXECUTABLE TRUE
    MACOSX_BUNDLE_GUI_IDENTIFIER com.ubibot.serialassistant
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
)


string(TIMESTAMP APP_BUILD_TIME "%Y-%m-%d %H:%M UTC" UTC)
target_compile_definitions(UbiBotSerialAssistant PRIVATE
    APP_VERSION="${PROJECT_VERSION}"
    APP_BUILD_TIME="${APP_BUILD_TIME}"
    APP_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

if(WIN32)
    configure_file(
        resources/app_version.rc.in
        ${CMAKE_CURRENT_BINARY_DIR}/app_version.rc
        @ONLY
    )
    target_sources(UbiBotSerialAssistant PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/app_version.rc
    )

    # Windows 10 as the minimum can only be declared where the linker *also*
    # embeds a manifest that says so. MSVC's default manifest lists the
    # Windows 10 supportedOS GUID, so the process reports 10.0 and the loader
    # accepts a 10.0 subsystem version -- that is what makes the released MSVC
    # build fail clearly on Windows 7/8.1 instead of with the misleading
    # "icu.dll was not found" that falls out of Qt's own ICU import.
    #
    # GNU ld's default manifest carries no supportedOS entry, so the identical
    # version makes the process report 6.x and the loader rejects the image
    # outright -- "0xC000007B, the application was unable to start correctly"
    # on Windows 10 itself, before a line of code runs. There the subsystem
    # version has to stay at its default.
    if(MSVC)
        target_link_options(UbiBotSerialAssistant PRIVATE /SUBSYSTEM:WINDOWS,10.0)
    else()
        target_link_options(UbiBotSerialAssistant PRIVATE -Wl,--subsystem,windows)
    endif()
endif()

qt_add_translations(UbiBotSerialAssistant
    TS_FILES
        translations/ubibot_zh_CN.ts
        translations/ubibot_zh_TW.ts
        translations/ubibot_ja.ts
        translations/ubibot_ko.ts
        translations/ubibot_ru.ts
        translations/ubibot_fr.ts
        translations/ubibot_it.ts
    RESOURCE_PREFIX "/i18n"
    LUPDATE_OPTIONS -no-obsolete -locations none
)

install(TARGETS UbiBotSerialAssistant
    BUNDLE DESTINATION .
    RUNTIME DESTINATION bin
)

# --- optional runnable folder ----------------------------------------------
# An executable taken straight out of the build tree only starts when Qt's bin
# and the toolchain's bin happen to be on PATH, which is what Qt Creator
# arranges and a plain double-click does not -- the result is a loader dialog
# that says nothing about the real cause. `cmake --build <dir> --target deploy`
# assembles a self-contained copy under <build>/deploy instead.
if(WIN32)
    get_filename_component(_ubibot_qt_bin "${Qt6_DIR}/../../../bin" ABSOLUTE)
    find_program(UBIBOT_WINDEPLOYQT NAMES windeployqt HINTS "${_ubibot_qt_bin}")
    if(UBIBOT_WINDEPLOYQT)
        set(_ubibot_deploy_dir "${CMAKE_BINARY_DIR}/deploy")
        add_custom_target(deploy
            COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_ubibot_deploy_dir}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_ubibot_deploy_dir}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "$<TARGET_FILE:UbiBotSerialAssistant>" "${_ubibot_deploy_dir}"
            COMMAND "${UBIBOT_WINDEPLOYQT}"
                    $<$<CONFIG:Debug>:--debug>$<$<NOT:$<CONFIG:Debug>>:--release>
                    --no-translations --no-system-d3d-compiler
                    "${_ubibot_deploy_dir}/$<TARGET_FILE_NAME:UbiBotSerialAssistant>"
            DEPENDS UbiBotSerialAssistant
            # Not the deploy dir: the first command deletes it, and a working
            # directory that disappears under the shell aborts the target.
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
            COMMENT "Assembling a self-contained copy in ${_ubibot_deploy_dir}"
            USES_TERMINAL
        )
    else()
        message(STATUS "UbiBot: windeployqt not found; the 'deploy' target is unavailable")
    endif()
endif()

# --- core unit tests -------------------------------------------------------
# The pure-logic helpers behind sending and receiving (CRC framing, HEX <-> text
# conversion, ANSI stripping). No Qt Widgets, no serial hardware, so they run on
# any build machine: ctest --test-dir build/Release
enable_testing()
add_executable(ubibot-core-tests
    tests/tst_core.cpp
    src/core/ansi_text.h
    src/core/ansi_text.cpp
    src/core/crc16.h
    src/core/crc16.cpp
    src/core/hex_text.h
    src/core/hex_text.cpp
    src/core/rx_line_buffer.h
    src/core/rx_line_buffer.cpp
    src/core/log_path.h
    src/core/log_path.cpp
)
target_include_directories(ubibot-core-tests PRIVATE src)
target_link_libraries(ubibot-core-tests PRIVATE Qt6::Core Qt6::Test)
if(MSVC)
    target_compile_options(ubibot-core-tests PRIVATE /utf-8 /W4 /permissive-)
else()
    target_compile_options(ubibot-core-tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME ubibot-core COMMAND ubibot-core-tests)

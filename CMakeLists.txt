cmake_minimum_required(VERSION 3.28)
project(shellstead VERSION 0.5.0 LANGUAGES C CXX)
set(SHELLSTEAD_PACKAGE_REVISION "32" CACHE STRING "Package revision suffix shown in the GUI About dialog")
if(SHELLSTEAD_PACKAGE_REVISION)
    set(SHELLSTEAD_FULL_VERSION "${PROJECT_VERSION}-${SHELLSTEAD_PACKAGE_REVISION}")
else()
    set(SHELLSTEAD_FULL_VERSION "${PROJECT_VERSION}")
endif()
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
include(FetchContent)
include(CTest)
include(CheckCXXSourceCompiles)
include(CMakePushCheckState)
find_package(Threads REQUIRED)

set(SHELLSTEAD_JTHREAD_COMPILE_OPTIONS "")
set(SHELLSTEAD_JTHREAD_LINK_OPTIONS "")
set(SHELLSTEAD_JTHREAD_COMPILE_DEFINITIONS "")
set(_shellstead_jthread_probe [[
#include <condition_variable>
#include <mutex>
#include <stop_token>
#include <thread>
int main() {
    std::mutex m;
    std::condition_variable cv;
    std::stop_source src;
    std::jthread t([&](std::stop_token st) {
        const std::stop_callback cb(st, [&] {
            std::scoped_lock lock(m);
            cv.notify_all();
        });
        std::unique_lock lock(m);
        cv.wait(lock, [&] { return st.stop_requested(); });
    });
    t.request_stop();
    src.request_stop();
    return 0;
}
]])
cmake_push_check_state(RESET)
set(CMAKE_REQUIRED_LIBRARIES Threads::Threads)
check_cxx_source_compiles("${_shellstead_jthread_probe}" SHELLSTEAD_HAVE_STD_JTHREAD)
if(NOT SHELLSTEAD_HAVE_STD_JTHREAD)
    set(CMAKE_REQUIRED_FLAGS "-fexperimental-library")
    check_cxx_source_compiles("${_shellstead_jthread_probe}" SHELLSTEAD_JTHREAD_COMPILE_EXPERIMENTAL)
    if(SHELLSTEAD_JTHREAD_COMPILE_EXPERIMENTAL)
        set(SHELLSTEAD_JTHREAD_COMPILE_OPTIONS "-fexperimental-library")
    else()
        set(CMAKE_REQUIRED_LINK_OPTIONS "-fexperimental-library")
        check_cxx_source_compiles("${_shellstead_jthread_probe}" SHELLSTEAD_JTHREAD_LINK_EXPERIMENTAL)
        if(SHELLSTEAD_JTHREAD_LINK_EXPERIMENTAL)
            set(SHELLSTEAD_JTHREAD_COMPILE_OPTIONS "-fexperimental-library")
            set(SHELLSTEAD_JTHREAD_LINK_OPTIONS "-fexperimental-library")
        else()
            set(CMAKE_REQUIRED_FLAGS "")
            set(CMAKE_REQUIRED_LINK_OPTIONS "")
            set(CMAKE_REQUIRED_DEFINITIONS "-D_LIBCPP_ENABLE_EXPERIMENTAL")
            check_cxx_source_compiles("${_shellstead_jthread_probe}" SHELLSTEAD_JTHREAD_DEFINE_EXPERIMENTAL)
            if(SHELLSTEAD_JTHREAD_DEFINE_EXPERIMENTAL)
                set(SHELLSTEAD_JTHREAD_COMPILE_DEFINITIONS "_LIBCPP_ENABLE_EXPERIMENTAL")
            else()
                message(FATAL_ERROR "C++20 std::jthread and std::stop_token are unavailable with the selected compiler and standard library")
            endif()
        endif()
    endif()
endif()
cmake_pop_check_state()
option(SHELLSTEAD_BUILD_GUI "Build the Qt 6.8 QRhi terminal GUI" OFF)
option(SHELLSTEAD_WEBENGINE "Build the optional Qt WebEngine overlay plugin" ON)
option(SHELLSTEAD_CLANG_TIDY "Run clang-tidy Core Guidelines checks during C++ compilation" OFF)
if(SHELLSTEAD_CLANG_TIDY)
    find_program(SHELLSTEAD_CLANG_TIDY_EXE NAMES clang-tidy REQUIRED)
    set(SHELLSTEAD_CLANG_TIDY_CMD "${SHELLSTEAD_CLANG_TIDY_EXE};--config-file=${CMAKE_CURRENT_SOURCE_DIR}/.clang-tidy")
endif()
set(Python3_FIND_VIRTUALENV FIRST)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.venv/bin/python" AND
   (NOT Python3_EXECUTABLE OR Python3_EXECUTABLE MATCHES "^/usr/bin/python"))
    set(Python3_EXECUTABLE "${CMAKE_CURRENT_SOURCE_DIR}/.venv/bin/python" CACHE FILEPATH "Python3 interpreter" FORCE)
endif()
if(Python3_EXECUTABLE AND NOT Python3_EXECUTABLE STREQUAL _Python3_EXECUTABLE)
    unset(_Python3_EXECUTABLE CACHE)
    unset(_Python3_INTERPRETER_PROPERTIES CACHE)
    unset(_Python3_INTERPRETER_SIGNATURE CACHE)
endif()
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
set(PROTOCOL_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/shellstead/protocol_registry.hpp")
add_custom_command(OUTPUT "${PROTOCOL_HEADER}"
    COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_schema.py" --output "${PROTOCOL_HEADER}"
    DEPENDS protocol/commands.json scripts/generate_schema.py
    VERBATIM)
add_custom_target(shellstead_protocol DEPENDS "${PROTOCOL_HEADER}")

# Immutable source pins. Each dependency can be supplied offline through
# -DFETCHCONTENT_SOURCE_DIR_<UPPERCASE_NAME>=/path/to/checkout.
FetchContent_Declare(json GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG 9cca280a4d0ccf0c08f47a99aa71d1b0e52f8d03) # v3.11.3
FetchContent_Declare(cli11 GIT_REPOSITORY https://github.com/CLIUtils/CLI11.git
    GIT_TAG 6c7b07a878ad834957b98d0f9ce1dbe0cb204fc9) # v2.4.2
FetchContent_Declare(ghostty GIT_REPOSITORY https://github.com/ghostty-org/ghostty.git
    GIT_TAG 83fb95624b0439ee660c2679b43b38c8b63769cd) # v1.4.0
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(CLI11_BUILD_TESTS OFF CACHE BOOL "" FORCE)
# Avoid additional platform-specific SIMD libraries in the first milestone.
set(GHOSTTY_ZIG_BUILD_FLAGS "-Dsimd=false;-Demit-themes=false;-Dvt-features=-kitty-graphics;-Dcpu=baseline;-j2" CACHE STRING "Ghostty Zig options")
FetchContent_MakeAvailable(json cli11 ghostty)

function(shellstead_configure_target target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8 /permissive-)
        target_compile_definitions(${target} PRIVATE _DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(SHELLSTEAD_JTHREAD_COMPILE_OPTIONS)
        target_compile_options(${target} PRIVATE ${SHELLSTEAD_JTHREAD_COMPILE_OPTIONS})
    endif()
    if(SHELLSTEAD_JTHREAD_LINK_OPTIONS)
        target_link_options(${target} PRIVATE ${SHELLSTEAD_JTHREAD_LINK_OPTIONS})
    endif()
    if(SHELLSTEAD_JTHREAD_COMPILE_DEFINITIONS)
        target_compile_definitions(${target} PRIVATE ${SHELLSTEAD_JTHREAD_COMPILE_DEFINITIONS})
    endif()
    if(SHELLSTEAD_CLANG_TIDY)
        set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY "${SHELLSTEAD_CLANG_TIDY_CMD}")
    endif()
endfunction()

add_library(shellstead_control src/platform.cpp src/ipc_server.cpp src/token_registry.cpp src/rate_limiter.cpp)
add_dependencies(shellstead_control shellstead_protocol)
target_include_directories(shellstead_control PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/generated" include)
target_link_libraries(shellstead_control PUBLIC nlohmann_json::nlohmann_json Threads::Threads)
target_compile_definitions(shellstead_control PUBLIC
    SHELLSTEAD_VERSION="${PROJECT_VERSION}"
    SHELLSTEAD_FULL_VERSION="${SHELLSTEAD_FULL_VERSION}")
add_library(shellstead_pty src/pty_session.cpp src/pty_frame.cpp src/pty_input.cpp)
target_include_directories(shellstead_pty PUBLIC include)
target_link_libraries(shellstead_pty PUBLIC ghostty-vt-static Threads::Threads nlohmann_json::nlohmann_json)
if(WIN32)
    target_sources(shellstead_pty PRIVATE src/pty_windows.cpp)
    target_link_libraries(shellstead_pty PUBLIC shellstead_control advapi32)
    target_link_libraries(shellstead_control PUBLIC ws2_32 bcrypt advapi32 shell32)
    target_compile_definitions(shellstead_control PUBLIC _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
else()
    target_sources(shellstead_pty PRIVATE src/pty_posix.cpp)
    find_library(UTIL_LIBRARY util)
    if(UTIL_LIBRARY)
        target_link_libraries(shellstead_pty PUBLIC ${UTIL_LIBRARY})
    endif()
endif()
add_executable(shellsteadctl src/shellsteadctl_main.cpp src/cli_extended.cpp src/cli_registry.cpp src/mcp_server.cpp)
target_link_libraries(shellsteadctl PRIVATE shellstead_control CLI11::CLI11)
install(DIRECTORY hooks skills DESTINATION share/shellstead)
install(PROGRAMS scripts/install_hooks.py DESTINATION share/shellstead/scripts)
add_executable(shellstead-headless src/main.cpp)
target_link_libraries(shellstead-headless PRIVATE shellstead_control shellstead_pty CLI11::CLI11)
add_library(shellstead_mux src/mux.cpp src/hook_runner.cpp src/inbox_store.cpp src/layout.cpp src/layout_store.cpp src/overlay_text.cpp src/overlay_file_reader.cpp src/pane_operations.cpp src/creation_queue.cpp src/retirement.cpp)
target_link_libraries(shellstead_mux PUBLIC shellstead_control shellstead_pty)
if(SHELLSTEAD_BUILD_GUI)
    target_compile_definitions(shellstead_mux PRIVATE SHELLSTEAD_GUI_CONTROL)
endif()
add_executable(shellstead-muxd src/muxd_main.cpp)
target_link_libraries(shellstead-muxd PRIVATE shellstead_mux CLI11::CLI11)
foreach(target shellstead_control shellstead_pty shellstead_mux shellsteadctl shellstead-headless shellstead-muxd)
    shellstead_configure_target(${target})
endforeach()
install(TARGETS shellsteadctl shellstead-headless shellstead-muxd RUNTIME DESTINATION bin)


if(SHELLSTEAD_BUILD_GUI)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Widgets Quick QuickControls2 ShaderTools)
    add_library(shellstead_hotkey STATIC src/gui/hotkey.cpp src/gui/hotkey.hpp)
    set_target_properties(shellstead_hotkey PROPERTIES AUTOMOC ON)
    target_include_directories(shellstead_hotkey PUBLIC src/gui PRIVATE include)
    target_link_libraries(shellstead_hotkey PUBLIC Qt6::Core Qt6::Gui)
    shellstead_configure_target(shellstead_hotkey)
    qt_add_executable(shellstead src/gui/main.cpp src/gui/bridge.cpp src/gui/bridge.hpp src/gui/window_activation.hpp
        src/gui/gui_layout_store.cpp src/gui/gui_layout_store.hpp
        src/gui/webengine_plugin.cpp src/gui/webengine_plugin.hpp
        src/gui/terminal_item.cpp src/gui/terminal_item.hpp src/gui/terminal_renderer.cpp src/gui/glyph_atlas.cpp src/gui/glyph_atlas.hpp src/gui/frame_runs.hpp
        src/gui/layer_shell.cpp src/gui/layer_shell.hpp)
    set_target_properties(shellstead PROPERTIES AUTOMOC ON WIN32_EXECUTABLE ON)
    # Use the SDK's native private-header target on every platform. A split
    # local SDK can explicitly supply headers without hard-coded user paths.
    set(SHELLSTEAD_QT_GUI_PRIVATE_INCLUDE_DIR "" CACHE PATH "Optional matching QtGui private-header directory containing rhi/qrhi.h")
    add_library(shellstead_gui_private INTERFACE)
    if(SHELLSTEAD_QT_GUI_PRIVATE_INCLUDE_DIR)
        if(NOT EXISTS "${SHELLSTEAD_QT_GUI_PRIVATE_INCLUDE_DIR}/rhi/qrhi.h")
            message(FATAL_ERROR "SHELLSTEAD_QT_GUI_PRIVATE_INCLUDE_DIR must contain rhi/qrhi.h from the matching Qt SDK")
        endif()
        target_include_directories(shellstead_gui_private INTERFACE "${SHELLSTEAD_QT_GUI_PRIVATE_INCLUDE_DIR}")
    elseif(TARGET Qt6::GuiPrivate)
        target_link_libraries(shellstead_gui_private INTERFACE Qt6::GuiPrivate)
    else()
        message(FATAL_ERROR "Matching QtGui private headers are required; install the SDK private development package or set SHELLSTEAD_QT_GUI_PRIVATE_INCLUDE_DIR")
    endif()
    target_link_libraries(shellstead PRIVATE shellstead_control CLI11::CLI11 Qt6::Core Qt6::Gui
        Qt6::Widgets Qt6::Quick Qt6::QuickControls2 shellstead_gui_private shellstead_hotkey)
    qt_add_resources(shellstead ui PREFIX "/" FILES src/gui/qml/Main.qml src/gui/qml/SessionView.qml src/gui/qml/QuickVisor.qml)
    qt_add_resources(shellstead desktop_icon PREFIX "/" FILES packaging/linux/io.github.vladush.Shellstead.svg)
    qt_add_shaders(shellstead terminal_shaders PREFIX "/shaders" BASE "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/shaders"
        FILES src/gui/shaders/terminal.vert src/gui/shaders/terminal.frag)
    if(WIN32)
        target_link_libraries(shellstead_hotkey PRIVATE user32)
    elseif(APPLE)
        target_link_libraries(shellstead_hotkey PRIVATE "-framework Carbon")
    else()
        find_package(Qt6 6.8 REQUIRED COMPONENTS DBus)
        target_sources(shellstead_hotkey PRIVATE src/gui/portal_shortcut.cpp src/gui/portal_shortcut.hpp)
        target_compile_definitions(shellstead_hotkey PRIVATE SHELLSTEAD_HAVE_PORTAL)
        target_link_libraries(shellstead_hotkey PUBLIC Qt6::DBus)
        find_package(X11 QUIET)
        if(X11_FOUND)
            target_compile_definitions(shellstead_hotkey PRIVATE SHELLSTEAD_HAVE_X11)
            target_link_libraries(shellstead_hotkey PRIVATE X11::X11)
        endif()
    endif()
    # Optional Wayland layer-shell docking for the Quick Terminal visor.
    # When LayerShellQt is unavailable the visor falls back to a standard
    # QQuickWindow; layer_shell.cpp must tolerate SHELLSTEAD_HAVE_LAYERSHELL
    # being undefined (see docs/quick-terminal-yakuake.md section 3.2).
    if(UNIX AND NOT APPLE)
        option(SHELLSTEAD_LAYERSHELL "Enable optional Wayland LayerShellQt visor docking" ON)
        if(SHELLSTEAD_LAYERSHELL)
            find_package(LayerShellQt QUIET)
            if(LayerShellQt_FOUND)
                target_compile_definitions(shellstead PRIVATE SHELLSTEAD_HAVE_LAYERSHELL)
                target_link_libraries(shellstead PRIVATE LayerShellQt::Interface)
            endif()
        endif()
    endif()
    shellstead_configure_target(shellstead)
    install(TARGETS shellstead RUNTIME DESTINATION bin)
    if(SHELLSTEAD_WEBENGINE)
        find_package(Qt6 6.8 QUIET COMPONENTS WebEngineQuick)
        configure_file(
            "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/webengine_metadata.json.in"
            "${CMAKE_CURRENT_BINARY_DIR}/generated/webengine_metadata.json"
            @ONLY)
        add_library(shellstead_webengine MODULE src/gui/webengine_module.cpp src/gui/webengine_plugin.hpp)
        set_source_files_properties(src/gui/webengine_module.cpp PROPERTIES
            OBJECT_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/generated/webengine_metadata.json")
        set_target_properties(shellstead_webengine PROPERTIES
            AUTOMOC ON
            PREFIX ""
            OUTPUT_NAME "shellstead-webengine"
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/webengine"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/webengine")
        if(CMAKE_CONFIGURATION_TYPES)
            foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
                string(TOUPPER "${config}" upper_config)
                set_target_properties(shellstead_webengine PROPERTIES
                    "LIBRARY_OUTPUT_DIRECTORY_${upper_config}" "${CMAKE_CURRENT_BINARY_DIR}/${config}/webengine"
                    "RUNTIME_OUTPUT_DIRECTORY_${upper_config}" "${CMAKE_CURRENT_BINARY_DIR}/${config}/webengine")
            endforeach()
        endif()
        target_include_directories(shellstead_webengine PRIVATE src/gui "${CMAKE_CURRENT_BINARY_DIR}/generated")
        target_compile_definitions(shellstead_webengine PRIVATE SHELLSTEAD_FULL_VERSION="${SHELLSTEAD_FULL_VERSION}")
        target_link_libraries(shellstead_webengine PRIVATE Qt6::Core)
        if(Qt6WebEngineQuick_FOUND)
            target_link_libraries(shellstead_webengine PRIVATE Qt6::WebEngineQuick)
            target_compile_definitions(shellstead_webengine PRIVATE SHELLSTEAD_HAVE_QT_WEBENGINE_DEV)
        endif()
        shellstead_configure_target(shellstead_webengine)
        add_custom_command(TARGET shellstead_webengine POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/qml/WebOverlay.qml"
                "$<TARGET_FILE_DIR:shellstead_webengine>/WebOverlay.qml"
            COMMENT "Copying WebOverlay.qml beside shellstead-webengine plugin")
        install(TARGETS shellstead_webengine LIBRARY DESTINATION lib/shellstead/webengine RUNTIME DESTINATION lib/shellstead/webengine)
        install(FILES src/gui/qml/WebOverlay.qml DESTINATION lib/shellstead/webengine)
    endif()
    if(BUILD_TESTING)
        find_package(Qt6 REQUIRED COMPONENTS Test)
        if(UNIX AND NOT APPLE)
            find_program(DBUS_RUN_SESSION_EXECUTABLE dbus-run-session REQUIRED)
            add_executable(portal-shortcut-test tests/portal_shortcut_test.cpp)
            target_include_directories(portal-shortcut-test PRIVATE include)
            target_link_libraries(portal-shortcut-test PRIVATE shellstead_hotkey Qt6::Test)
            shellstead_configure_target(portal-shortcut-test)
            add_test(NAME portal-shortcut COMMAND "${DBUS_RUN_SESSION_EXECUTABLE}" -- $<TARGET_FILE:portal-shortcut-test>)
            set_tests_properties(portal-shortcut PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
        endif()
        qt_add_executable(gui-bridge-test tests/gui_bridge_test.cpp src/gui/bridge.cpp src/gui/bridge.hpp src/gui/gui_layout_store.cpp src/gui/gui_layout_store.hpp src/gui/webengine_plugin.cpp src/gui/webengine_plugin.hpp src/gui/window_activation.hpp)
        set_target_properties(gui-bridge-test PROPERTIES AUTOMOC ON)
        target_include_directories(gui-bridge-test PRIVATE src/gui)
        target_link_libraries(gui-bridge-test PRIVATE shellstead_control Qt6::Core Qt6::Gui Qt6::Qml Qt6::Widgets Qt6::Test)
        shellstead_configure_target(gui-bridge-test)
        add_test(NAME gui-bridge COMMAND gui-bridge-test)
        set_tests_properties(gui-bridge PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)
        qt_add_executable(terminal-item-test tests/terminal_item_test.cpp
            src/gui/bridge.cpp src/gui/bridge.hpp
            src/gui/gui_layout_store.cpp src/gui/gui_layout_store.hpp
            src/gui/webengine_plugin.cpp src/gui/webengine_plugin.hpp
            src/gui/terminal_item.cpp src/gui/terminal_item.hpp
            src/gui/terminal_renderer.cpp src/gui/glyph_atlas.cpp src/gui/glyph_atlas.hpp
            src/gui/frame_runs.hpp)
        set_target_properties(terminal-item-test PROPERTIES AUTOMOC ON)
        target_include_directories(terminal-item-test PRIVATE src/gui)
        target_link_libraries(terminal-item-test PRIVATE shellstead_control Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Quick Qt6::Test shellstead_gui_private)
        shellstead_configure_target(terminal-item-test)
        add_test(NAME terminal-item COMMAND terminal-item-test)
        set_tests_properties(terminal-item PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
    add_executable(glyph-atlas-test tests/glyph_atlas_test.cpp src/gui/glyph_atlas.cpp src/gui/glyph_atlas.hpp)
    target_include_directories(glyph-atlas-test PRIVATE include src/gui)
    target_link_libraries(glyph-atlas-test PRIVATE Qt6::Core Qt6::Gui)
    shellstead_configure_target(glyph-atlas-test)
    add_test(NAME glyph-atlas COMMAND glyph-atlas-test)
    set_tests_properties(glyph-atlas PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
        qt_add_executable(gui-driver tests/gui_driver.cpp src/gui/bridge.cpp src/gui/bridge.hpp
            src/gui/gui_layout_store.cpp src/gui/gui_layout_store.hpp
            src/gui/webengine_plugin.cpp src/gui/webengine_plugin.hpp
            src/gui/terminal_item.cpp src/gui/terminal_item.hpp src/gui/terminal_renderer.cpp src/gui/glyph_atlas.cpp src/gui/glyph_atlas.hpp src/gui/frame_runs.hpp)
        set_target_properties(gui-driver PROPERTIES AUTOMOC ON)
        target_include_directories(gui-driver PRIVATE src/gui)
        target_link_libraries(gui-driver PRIVATE shellstead_control Qt6::Core Qt6::Gui
            Qt6::Widgets Qt6::Quick Qt6::QuickControls2 Qt6::Test shellstead_gui_private)
        shellstead_configure_target(gui-driver)
        qt_add_resources(gui-driver test_icon PREFIX "/" FILES packaging/linux/io.github.vladush.Shellstead.svg)
        qt_add_resources(gui-driver test_ui PREFIX "/" FILES src/gui/qml/Main.qml src/gui/qml/SessionView.qml src/gui/qml/QuickVisor.qml)
        qt_add_shaders(gui-driver test_terminal_shaders PREFIX "/shaders" BASE "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/shaders"
            FILES src/gui/shaders/terminal.vert src/gui/shaders/terminal.frag)
    endif()

endif()

if(BUILD_TESTING)
    option(SHELLSTEAD_TEST_TCP_ONLY "Explicitly exercise only TCP when AF_UNIX is unavailable" OFF)
    add_executable(event-ring-test tests/event_ring.cpp)
    target_link_libraries(event-ring-test PRIVATE shellstead_control)
    add_test(NAME event-ring COMMAND event-ring-test)
    add_executable(inbox-store-test tests/inbox_store_test.cpp)
    target_link_libraries(inbox-store-test PRIVATE shellstead_mux)
    add_test(NAME inbox-store COMMAND inbox-store-test)
    add_executable(token-registry-test tests/token_registry_test.cpp)
    target_link_libraries(token-registry-test PRIVATE shellstead_control)
    add_test(NAME token-registry COMMAND token-registry-test)
    add_executable(rate-limiter-test tests/rate_limiter_test.cpp)
    target_link_libraries(rate-limiter-test PRIVATE shellstead_control)
    shellstead_configure_target(rate-limiter-test)
    add_test(NAME rate-limiter COMMAND rate-limiter-test)
    add_executable(hook-runner-test tests/hook_runner_test.cpp)
    target_link_libraries(hook-runner-test PRIVATE shellstead_mux)
    shellstead_configure_target(hook-runner-test)
    add_test(NAME hook-runner COMMAND hook-runner-test)
    set_tests_properties(hook-runner PROPERTIES TIMEOUT 30)
    add_executable(brand-environment-test tests/brand_environment.cpp)
    target_link_libraries(brand-environment-test PRIVATE shellstead_control)
    add_test(NAME brand-environment COMMAND brand-environment-test)
    add_executable(protocol-validation-test tests/protocol_validation_test.cpp)
    target_link_libraries(protocol-validation-test PRIVATE shellstead_control)
    add_test(NAME protocol-validation COMMAND protocol-validation-test)
    set_tests_properties(protocol-validation PROPERTIES TIMEOUT 30)
    # Manual stage timings, deliberately excluded from CTest and default builds.
    add_executable(frame-benchmark EXCLUDE_FROM_ALL tests/frame_benchmark.cpp)
    target_link_libraries(frame-benchmark PRIVATE shellstead_pty)
    add_executable(layout-test tests/layout_test.cpp)
    target_link_libraries(layout-test PRIVATE shellstead_mux)
    add_test(NAME layout COMMAND layout-test)
    add_executable(layout-store-test tests/layout_store_test.cpp)
    target_link_libraries(layout-store-test PRIVATE shellstead_mux)
    add_test(NAME layout-store COMMAND layout-store-test)
    add_executable(mux-restore-test tests/mux_restore_test.cpp)
    target_link_libraries(mux-restore-test PRIVATE shellstead_mux)
    add_test(NAME mux-restore COMMAND mux-restore-test)
    add_executable(overlay-text-test tests/overlay_text_test.cpp)
    target_link_libraries(overlay-text-test PRIVATE shellstead_mux)
    add_test(NAME overlay-text COMMAND overlay-text-test)
    add_executable(overlay-async-test tests/overlay_async_test.cpp)
    target_link_libraries(overlay-async-test PRIVATE shellstead_mux)
    add_test(NAME overlay-async COMMAND overlay-async-test)
    add_executable(ipc-serialization-test tests/ipc_serialization_test.cpp)
    target_link_libraries(ipc-serialization-test PRIVATE shellstead_control)
    add_test(NAME ipc-serialization COMMAND ipc-serialization-test)
    add_executable(ipc-deferred-test tests/ipc_deferred_test.cpp)
    target_link_libraries(ipc-deferred-test PRIVATE shellstead_control)
    add_test(NAME ipc-deferred COMMAND ipc-deferred-test)
    add_executable(ipc-keepalive-test tests/ipc_keepalive_test.cpp)
    target_link_libraries(ipc-keepalive-test PRIVATE shellstead_control)
    shellstead_configure_target(ipc-keepalive-test)
    add_test(NAME ipc-keepalive COMMAND ipc-keepalive-test)
    add_executable(pty-lifecycle-test tests/pty_lifecycle_test.cpp)
    target_link_libraries(pty-lifecycle-test PRIVATE shellstead_pty shellstead_control)
    add_test(NAME pty-lifecycle COMMAND pty-lifecycle-test)
    add_executable(retirement-test tests/retirement_test.cpp)
    target_link_libraries(retirement-test PRIVATE shellstead_mux)
    add_test(NAME retirement COMMAND retirement-test)
    add_executable(pane-operations-test tests/pane_operations_test.cpp)
    target_link_libraries(pane-operations-test PRIVATE shellstead_mux)
    add_test(NAME pane-operations COMMAND pane-operations-test)
    add_executable(mux-pane-operations-test tests/mux_pane_operations_test.cpp)
    target_link_libraries(mux-pane-operations-test PRIVATE shellstead_mux)
    add_test(NAME mux-pane-operations COMMAND mux-pane-operations-test)
    add_executable(mux-creation-test tests/mux_creation_test.cpp)
    target_link_libraries(mux-creation-test PRIVATE shellstead_mux)
    add_test(NAME mux-creation COMMAND mux-creation-test)
    add_executable(mux-snapshot-test tests/mux_snapshot_test.cpp)
    target_link_libraries(mux-snapshot-test PRIVATE shellstead_mux)
    add_test(NAME mux-snapshot COMMAND mux-snapshot-test)
    foreach(target event-ring-test inbox-store-test brand-environment-test protocol-validation-test frame-benchmark
            layout-test layout-store-test mux-restore-test overlay-text-test overlay-async-test
            ipc-serialization-test ipc-deferred-test pty-lifecycle-test retirement-test
            pane-operations-test mux-pane-operations-test mux-creation-test mux-snapshot-test)
        shellstead_configure_target(${target})
    endforeach()
    add_test(NAME generated-protocol COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_schema.py --check)
    add_test(NAME clean-branding COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/clean_branding_test.py)
    if(SHELLSTEAD_TEST_TCP_ONLY)
        set(_test_mode --tcp-only)
    endif()
    add_test(NAME conformance COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/conformance_test.py
        --daemon $<TARGET_FILE:shellstead-muxd> --cli $<TARGET_FILE:shellsteadctl> ${_test_mode})
    add_test(NAME mcp-test COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/mcp_test.py
        --daemon $<TARGET_FILE:shellstead-muxd> --cli $<TARGET_FILE:shellsteadctl> ${_test_mode})
    add_test(NAME cli-wire COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_wire.py
        --cli $<TARGET_FILE:shellsteadctl>)
    if(SHELLSTEAD_TEST_TCP_ONLY)
        set(_test_mode --tcp-only)
    endif()
    add_test(NAME headless-integration COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration.py
        --host $<TARGET_FILE:shellstead-headless> --cli $<TARGET_FILE:shellsteadctl> ${_test_mode})
    add_test(NAME mux-integration COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/mux_integration.py
        --daemon $<TARGET_FILE:shellstead-muxd> --cli $<TARGET_FILE:shellsteadctl> ${_test_mode})
    add_test(NAME hooks COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/hooks_test.py
        --daemon $<TARGET_FILE:shellstead-muxd> --cli $<TARGET_FILE:shellsteadctl> ${_test_mode})
    add_test(NAME persistence-integration COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/persistence_integration.py
        --daemon $<TARGET_FILE:shellstead-muxd> --cli $<TARGET_FILE:shellsteadctl> ${_test_mode})
    add_test(NAME overlay-integration COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/overlay_integration.py
        --daemon $<TARGET_FILE:shellstead-muxd> --cli $<TARGET_FILE:shellsteadctl> ${_test_mode})
    add_test(NAME lifecycle-integration COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/lifecycle_integration.py
        --daemon $<TARGET_FILE:shellstead-muxd> --cli $<TARGET_FILE:shellsteadctl> ${_test_mode})
    add_test(NAME wait-integration COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/wait_integration.py
        --daemon $<TARGET_FILE:shellstead-muxd> --cli $<TARGET_FILE:shellsteadctl> ${_test_mode})
    add_test(NAME stress-integration COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/stress_integration.py
        --daemon $<TARGET_FILE:shellstead-muxd> ${_test_mode})
    add_test(NAME stress-integration-tcp COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/stress_integration.py
        --daemon $<TARGET_FILE:shellstead-muxd> --tcp-only)
    set_tests_properties(lifecycle-integration stress-integration stress-integration-tcp PROPERTIES SKIP_RETURN_CODE 77)
    set_tests_properties(stress-integration stress-integration-tcp PROPERTIES TIMEOUT 120)
    set_tests_properties(headless-integration mux-integration hooks conformance mcp-test persistence-integration layout-store mux-restore overlay-text overlay-async ipc-serialization overlay-integration ipc-deferred pty-lifecycle lifecycle-integration retirement pane-operations mux-pane-operations mux-creation mux-snapshot wait-integration PROPERTIES TIMEOUT 90)
endif()

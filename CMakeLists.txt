cmake_minimum_required(VERSION 3.28)
project(shellstead VERSION 0.5.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
include(FetchContent)
include(CTest)
find_package(Threads REQUIRED)

# Legacy cache flags remain accepted; an explicitly supplied new flag wins.
foreach(flag BUILD_GUI TEST_TCP_ONLY)
    if(DEFINED AGTERM_${flag} AND NOT DEFINED SHELLSTEAD_${flag})
        set(SHELLSTEAD_${flag} "${AGTERM_${flag}}" CACHE BOOL "Legacy option alias")
    endif()
endforeach()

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

add_library(shellstead_control src/platform.cpp src/ipc_server.cpp)
target_include_directories(shellstead_control PUBLIC include)
target_link_libraries(shellstead_control PUBLIC nlohmann_json::nlohmann_json Threads::Threads)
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
foreach(target shellstead_control shellstead_pty)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8 /permissive-)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()
add_executable(shellsteadctl src/shellsteadctl_main.cpp src/cli_extended.cpp)
target_link_libraries(shellsteadctl PRIVATE shellstead_control CLI11::CLI11)
add_executable(shellstead-headless src/main.cpp)
target_link_libraries(shellstead-headless PRIVATE shellstead_control shellstead_pty CLI11::CLI11)
add_library(shellstead_mux src/mux.cpp)
target_link_libraries(shellstead_mux PUBLIC shellstead_control shellstead_pty)
add_executable(shellstead-muxd src/muxd_main.cpp)
target_link_libraries(shellstead-muxd PRIVATE shellstead_mux CLI11::CLI11)
install(TARGETS shellsteadctl shellstead-headless shellstead-muxd RUNTIME DESTINATION bin)

option(SHELLSTEAD_BUILD_GUI "Build the Qt 6.8 QRhi terminal GUI" OFF)
if(SHELLSTEAD_BUILD_GUI)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Quick QuickControls2 ShaderTools)
    qt_add_executable(shellstead src/gui/main.cpp src/gui/bridge.cpp src/gui/bridge.hpp
        src/gui/terminal_item.cpp src/gui/terminal_item.hpp src/gui/terminal_renderer.cpp
        src/gui/hotkey.cpp src/gui/hotkey.hpp)
    set_target_properties(shellstead PROPERTIES AUTOMOC ON)
    target_compile_definitions(shellstead PRIVATE SHELLSTEAD_VERSION="${PROJECT_VERSION}")
    target_link_libraries(shellstead PRIVATE shellstead_control CLI11::CLI11 Qt6::Core Qt6::Gui
        Qt6::GuiPrivate Qt6::Quick Qt6::QuickControls2)
    qt_add_resources(shellstead ui PREFIX "/" FILES src/gui/qml/Main.qml src/gui/qml/SessionView.qml)
    qt_add_resources(shellstead desktop_icon PREFIX "/" FILES packaging/linux/local.shellstead.Shellstead.svg)
    qt_add_shaders(shellstead terminal_shaders PREFIX "/shaders" BASE "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/shaders"
        FILES src/gui/shaders/terminal.vert src/gui/shaders/terminal.frag)
    if(WIN32)
        target_link_libraries(shellstead PRIVATE user32)
    elseif(APPLE)
        target_link_libraries(shellstead PRIVATE "-framework Carbon")
    else()
        find_package(X11 QUIET)
        if(X11_FOUND)
            target_compile_definitions(shellstead PRIVATE SHELLSTEAD_HAVE_X11)
            target_link_libraries(shellstead PRIVATE X11::X11)
        endif()
    endif()
    install(TARGETS shellstead RUNTIME DESTINATION bin)
    if(BUILD_TESTING)
        find_package(Qt6 REQUIRED COMPONENTS Test)
        qt_add_executable(gui-driver tests/gui_driver.cpp src/gui/bridge.cpp src/gui/bridge.hpp
            src/gui/terminal_item.cpp src/gui/terminal_item.hpp src/gui/terminal_renderer.cpp)
        set_target_properties(gui-driver PROPERTIES AUTOMOC ON)
        target_include_directories(gui-driver PRIVATE src/gui)
        target_link_libraries(gui-driver PRIVATE shellstead_control Qt6::Core Qt6::Gui Qt6::GuiPrivate
            Qt6::Quick Qt6::QuickControls2 Qt6::Test)
        qt_add_resources(gui-driver test_ui PREFIX "/" FILES src/gui/qml/Main.qml src/gui/qml/SessionView.qml)
        qt_add_shaders(gui-driver test_terminal_shaders PREFIX "/shaders" BASE "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/shaders"
            FILES src/gui/shaders/terminal.vert src/gui/shaders/terminal.frag)
    endif()

endif()

if(BUILD_TESTING)
    option(SHELLSTEAD_TEST_TCP_ONLY "Explicitly exercise only TCP when AF_UNIX is unavailable" OFF)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_executable(event-ring-test tests/event_ring.cpp)
    target_link_libraries(event-ring-test PRIVATE shellstead_control)
    add_test(NAME event-ring COMMAND event-ring-test)
    add_executable(brand-environment-test tests/brand_environment.cpp)
    target_link_libraries(brand-environment-test PRIVATE shellstead_control)
    add_test(NAME brand-environment COMMAND brand-environment-test)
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
    set_tests_properties(headless-integration mux-integration hooks PROPERTIES TIMEOUT 90)
endif()

# Keep legacy command names usable in source builds and cmake --install, too.
function(shellstead_alias target alias)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${target}>"
            "$<TARGET_FILE_DIR:${target}>/${alias}${CMAKE_EXECUTABLE_SUFFIX}")
    # Copy the installed binary, after CMake has applied its install-time RPATH.
    install(CODE "file(COPY_FILE \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin/${target}${CMAKE_EXECUTABLE_SUFFIX}\" \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin/${alias}${CMAKE_EXECUTABLE_SUFFIX}\" ONLY_IF_DIFFERENT)")
endfunction()
shellstead_alias(shellsteadctl agtermctl)
shellstead_alias(shellsteadctl agterm-xctl)
shellstead_alias(shellstead-headless agterm-headless)
shellstead_alias(shellstead-muxd agterm-muxd)
if(TARGET shellstead)
    shellstead_alias(shellstead agterm)
    shellstead_alias(shellstead agterm-x)
endif()

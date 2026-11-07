cmake_minimum_required(VERSION 3.28)
project(agterm_x VERSION 0.4.1 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
include(FetchContent)
include(CTest)
find_package(Threads REQUIRED)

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

add_library(agterm_control src/platform.cpp src/ipc_server.cpp)
target_include_directories(agterm_control PUBLIC include)
target_link_libraries(agterm_control PUBLIC nlohmann_json::nlohmann_json Threads::Threads)
add_library(agterm_pty src/pty_session.cpp src/pty_frame.cpp src/pty_input.cpp)
target_include_directories(agterm_pty PUBLIC include)
target_link_libraries(agterm_pty PUBLIC ghostty-vt-static Threads::Threads nlohmann_json::nlohmann_json)
if(WIN32)
    target_sources(agterm_pty PRIVATE src/pty_windows.cpp)
    target_link_libraries(agterm_pty PUBLIC agterm_control advapi32)
    target_link_libraries(agterm_control PUBLIC ws2_32 bcrypt advapi32 shell32)
    target_compile_definitions(agterm_control PUBLIC _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
else()
    target_sources(agterm_pty PRIVATE src/pty_posix.cpp)
    find_library(UTIL_LIBRARY util)
    if(UTIL_LIBRARY)
        target_link_libraries(agterm_pty PUBLIC ${UTIL_LIBRARY})
    endif()
endif()
foreach(target agterm_control agterm_pty)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8 /permissive-)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()
add_executable(agtermctl src/agtermctl_main.cpp src/cli_extended.cpp)
target_link_libraries(agtermctl PRIVATE agterm_control CLI11::CLI11)
add_executable(agterm-headless src/main.cpp)
target_link_libraries(agterm-headless PRIVATE agterm_control agterm_pty CLI11::CLI11)
add_library(agterm_mux src/mux.cpp)
target_link_libraries(agterm_mux PUBLIC agterm_control agterm_pty)
add_executable(agterm-muxd src/muxd_main.cpp)
target_link_libraries(agterm-muxd PRIVATE agterm_mux CLI11::CLI11)
install(TARGETS agtermctl agterm-headless agterm-muxd RUNTIME DESTINATION bin)

option(AGTERM_BUILD_GUI "Build the Qt 6.8 QRhi terminal GUI" OFF)
if(AGTERM_BUILD_GUI)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Quick QuickControls2 ShaderTools)
    qt_add_executable(agterm src/gui/main.cpp src/gui/bridge.cpp src/gui/bridge.hpp
        src/gui/terminal_item.cpp src/gui/terminal_item.hpp src/gui/terminal_renderer.cpp
        src/gui/hotkey.cpp src/gui/hotkey.hpp)
    set_target_properties(agterm PROPERTIES AUTOMOC ON)
    target_compile_definitions(agterm PRIVATE AGTERM_VERSION="${PROJECT_VERSION}")
    target_link_libraries(agterm PRIVATE agterm_control CLI11::CLI11 Qt6::Core Qt6::Gui
        Qt6::GuiPrivate Qt6::Quick Qt6::QuickControls2)
    qt_add_resources(agterm ui PREFIX "/" FILES src/gui/qml/Main.qml src/gui/qml/SessionView.qml)
    qt_add_resources(agterm desktop_icon PREFIX "/" FILES packaging/linux/local.agtermx.AgtermX.svg)
    qt_add_shaders(agterm terminal_shaders PREFIX "/shaders" BASE "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/shaders"
        FILES src/gui/shaders/terminal.vert src/gui/shaders/terminal.frag)
    if(WIN32)
        target_link_libraries(agterm PRIVATE user32)
    elseif(APPLE)
        target_link_libraries(agterm PRIVATE "-framework Carbon")
    else()
        find_package(X11 QUIET)
        if(X11_FOUND)
            target_compile_definitions(agterm PRIVATE AGTERM_HAVE_X11)
            target_link_libraries(agterm PRIVATE X11::X11)
        endif()
    endif()
    install(TARGETS agterm RUNTIME DESTINATION bin)
    if(BUILD_TESTING)
        find_package(Qt6 REQUIRED COMPONENTS Test)
        qt_add_executable(gui-driver tests/gui_driver.cpp src/gui/bridge.cpp src/gui/bridge.hpp
            src/gui/terminal_item.cpp src/gui/terminal_item.hpp src/gui/terminal_renderer.cpp)
        set_target_properties(gui-driver PROPERTIES AUTOMOC ON)
        target_include_directories(gui-driver PRIVATE src/gui)
        target_link_libraries(gui-driver PRIVATE agterm_control Qt6::Core Qt6::Gui Qt6::GuiPrivate
            Qt6::Quick Qt6::QuickControls2 Qt6::Test)
        qt_add_resources(gui-driver test_ui PREFIX "/" FILES src/gui/qml/Main.qml src/gui/qml/SessionView.qml)
        qt_add_shaders(gui-driver test_terminal_shaders PREFIX "/shaders" BASE "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/shaders"
            FILES src/gui/shaders/terminal.vert src/gui/shaders/terminal.frag)
    endif()

endif()

if(BUILD_TESTING)
    option(AGTERM_TEST_TCP_ONLY "Explicitly exercise only TCP when AF_UNIX is unavailable" OFF)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_executable(event-ring-test tests/event_ring.cpp)
    target_link_libraries(event-ring-test PRIVATE agterm_control)
    add_test(NAME event-ring COMMAND event-ring-test)
    add_test(NAME cli-wire COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_wire.py
        --cli $<TARGET_FILE:agtermctl>)
    if(AGTERM_TEST_TCP_ONLY)
        set(_test_mode --tcp-only)
    endif()
    add_test(NAME headless-integration COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration.py
        --host $<TARGET_FILE:agterm-headless> --cli $<TARGET_FILE:agtermctl> ${_test_mode})
    add_test(NAME mux-integration COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/mux_integration.py
        --daemon $<TARGET_FILE:agterm-muxd> --cli $<TARGET_FILE:agtermctl> ${_test_mode})
    add_test(NAME hooks COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/hooks_test.py
        --daemon $<TARGET_FILE:agterm-muxd> --cli $<TARGET_FILE:agtermctl> ${_test_mode})
    set_tests_properties(headless-integration mux-integration hooks PROPERTIES TIMEOUT 90)
endif()

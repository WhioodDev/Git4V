cmake_minimum_required(VERSION 3.20)
project(GitP4 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Path to the extracted Perforce C++ API (the folder containing include/ and lib/).
# Leave empty to build with the mock backend only.
set(P4API_ROOT "" CACHE PATH "Perforce C++ API root (contains include/p4 and lib)")

set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)

add_library(imgui STATIC
    ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp ${IMGUI_DIR}/imgui_demo.cpp
    ${IMGUI_DIR}/misc/cpp/imgui_stdlib.cpp)
target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/misc/cpp)

# Everything that is platform independent (plus the Win32 watcher, guarded by _WIN32).
file(GLOB GITP4_CORE_SOURCES CONFIGURE_DEPENDS
    src/core/*.cpp src/diff/*.cpp src/watch/*.cpp src/ui/*.cpp src/app/App.cpp src/mock/*.cpp)
add_library(gitp4_core STATIC ${GITP4_CORE_SOURCES})
target_include_directories(gitp4_core PUBLIC src)
target_link_libraries(gitp4_core PUBLIC imgui)
if(MSVC)
    target_compile_options(gitp4_core PRIVATE /W4 /permissive- /utf-8)
    target_compile_definitions(gitp4_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
else()
    target_compile_options(gitp4_core PRIVATE -Wall -Wextra)
    find_package(Threads REQUIRED)
    target_link_libraries(gitp4_core PUBLIC Threads::Threads)
endif()

# Real Perforce backend (only when P4API_ROOT is given).
if(P4API_ROOT)
    include(cmake/P4API.cmake)   # defines target p4api (written by the backend module)
    add_library(gitp4_p4 STATIC src/p4/P4Backend.cpp)
    target_link_libraries(gitp4_p4 PUBLIC gitp4_core p4api)
    target_compile_definitions(gitp4_p4 PUBLIC GITP4_WITH_P4API)
endif()

# Windows desktop app.
if(WIN32)
    enable_language(RC)
    add_executable(gitp4 WIN32
        src/app/main_win32_dx11.cpp
        src/app/Git4V.rc
        ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
        ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
    target_include_directories(gitp4 PRIVATE ${IMGUI_DIR}/backends)
    set_target_properties(gitp4 PROPERTIES OUTPUT_NAME Git4V)  # build\<config>\Git4V.exe
    target_link_libraries(gitp4 PRIVATE gitp4_core d3d11 d3dcompiler dxgi winhttp crypt32 bcrypt)
    if(P4API_ROOT)
        target_link_libraries(gitp4 PRIVATE gitp4_p4)
    endif()
    if(MSVC)
        target_compile_options(gitp4 PRIVATE /utf-8)
    endif()
endif()

# Headless tests: unit tests + runs the whole UI for a few hundred frames on the mock backend.
file(GLOB GITP4_TEST_SOURCES CONFIGURE_DEPENDS tests/*.cpp)
add_executable(gitp4_tests ${GITP4_TEST_SOURCES})
target_link_libraries(gitp4_tests PRIVATE gitp4_core)
if(WIN32)
    target_link_libraries(gitp4_tests PRIVATE winhttp crypt32 bcrypt)
endif()
enable_testing()
add_test(NAME gitp4_tests COMMAND gitp4_tests)

# Read-only connection probe for the real backend.
if(P4API_ROOT)
    add_executable(p4probe tools/p4probe.cpp)
    target_link_libraries(p4probe PRIVATE gitp4_p4)
endif()

cmake_minimum_required(VERSION 3.20)
project(MondrianWin VERSION 1.3.0 LANGUAGES C CXX RC)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Link static CRT (/MT in Release, /MTd in Debug) across all targets including FetchContent
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Put all executables in the same output folder per configuration
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin/Release")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin/Debug")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}/bin/RelWithDebInfo")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_BINARY_DIR}/bin/MinSizeRel")

if(MSVC)
    # Remove /RTC1 and /Od from C Debug flags so mondrian.c can use /O2 /fp:fast even in Debug
    string(REPLACE "/RTC1" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
    string(REPLACE "/Od" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
endif()

# ---- Mondrian core static library ----
add_library(mondrian_core STATIC
    "${CMAKE_CURRENT_SOURCE_DIR}/../c/mondrian.c"
)
target_include_directories(mondrian_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/../c"
)
if(MSVC)
    target_compile_options(mondrian_core PRIVATE /O2 /fp:fast /W3)
    target_compile_definitions(mondrian_core PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(mondrian_core PRIVATE -O3 -ffast-math)
endif()

# ---- FetchContent dependencies ----
include(FetchContent)

set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG 3.4
    GIT_SHALLOW TRUE
)

FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.8
    GIT_SHALLOW TRUE
)

FetchContent_Declare(
    miniaudio
    GIT_REPOSITORY https://github.com/mackron/miniaudio.git
    GIT_TAG 0.11.21
    GIT_SHALLOW TRUE
)

FetchContent_MakeAvailable(glfw imgui)

# miniaudio is a single header with no CMakeLists.txt, so populate it without add_subdirectory
FetchContent_GetProperties(miniaudio)
if(NOT miniaudio_POPULATED)
    FetchContent_Populate(miniaudio)
endif()

# Dear ImGui static library (GLFW + OpenGL3 backend)
add_library(imgui STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp"
)
target_include_directories(imgui PUBLIC
    "${imgui_SOURCE_DIR}"
    "${imgui_SOURCE_DIR}/backends"
)
target_link_libraries(imgui PUBLIC glfw opengl32)
if(MSVC)
    target_compile_definitions(imgui PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# ---- Mondrian Windows GUI application ----
add_executable(Mondrian WIN32
    src/main.cpp
    src/settings.cpp
    src/ptt.cpp
    src/reporter_protocol.cpp
    src/reporter.cpp
    src/audio_engine.cpp
    src/dsp_worker.cpp
    src/ui.cpp
    mondrian.rc
)
set_target_properties(Mondrian PROPERTIES OUTPUT_NAME "Mondrian")
target_include_directories(Mondrian PRIVATE
    src
    "${miniaudio_SOURCE_DIR}"
)
target_compile_definitions(Mondrian PRIVATE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
    target_compile_options(Mondrian PRIVATE /W3)
endif()
target_link_libraries(Mondrian PRIVATE
    mondrian_core
    glfw
    imgui
    opengl32
    winmm
    ole32
    ws2_32
    winhttp
    shell32
    uuid
)

# ---- Mondrian console self-test ----
add_executable(mondrian_selftest
    src/selftest.cpp
)
target_compile_definitions(mondrian_selftest PRIVATE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
    target_compile_options(mondrian_selftest PRIVATE /W3)
endif()
target_link_libraries(mondrian_selftest PRIVATE
    mondrian_core
)

# ---- Mondrian reporter offline protocol unit test ----
add_executable(mondrian_reporter_test
    src/reporter_test.cpp
    src/reporter_protocol.cpp
)
target_include_directories(mondrian_reporter_test PRIVATE
    src
)
target_compile_definitions(mondrian_reporter_test PRIVATE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
    target_compile_options(mondrian_reporter_test PRIVATE /W3)
endif()

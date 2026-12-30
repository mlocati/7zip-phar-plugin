cmake_minimum_required(VERSION 3.20)

# Always 0.0.0 in the repository: the actual version is set when building the releases
set(PLUGIN_VERSION "0.0.0" CACHE STRING "Version of the plugin (major.minor.patch)")
if(NOT PLUGIN_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "Invalid PLUGIN_VERSION: ${PLUGIN_VERSION}")
endif()

project(7zip-phar-plugin
    VERSION ${PLUGIN_VERSION}
    HOMEPAGE_URL https://github.com/mlocati/7zip-phar-plugin
    LANGUAGES CXX RC
)

if(NOT MSVC)
    message(FATAL_ERROR "Only MSVC is supported")
endif()

set(COPYRIGHT_YEARS 2026)
string(TIMESTAMP CURRENT_YEAR "%Y" UTC)
if(CURRENT_YEAR GREATER COPYRIGHT_YEARS)
    string(APPEND COPYRIGHT_YEARS "-${CURRENT_YEAR}")
endif()
configure_file(src/version.rc.in version.rc @ONLY)

add_library(phar MODULE
    src/Handler.cpp
    src/Phar.cpp
    src/Phar.h
    src/SevenZip.h
    src/phar.def
    "${CMAKE_CURRENT_BINARY_DIR}/version.rc"
)
target_compile_features(phar PRIVATE cxx_std_17)
target_compile_definitions(phar PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(phar PRIVATE /W4 /WX /permissive- /utf-8 /guard:cf)
target_link_options(phar PRIVATE /guard:cf)
target_link_libraries(phar PRIVATE bcrypt ole32 oleaut32)
# No dependency on the Visual C++ redistributable
set_property(TARGET phar PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

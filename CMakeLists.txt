cmake_minimum_required(VERSION 3.20)

project(7zip-phar-plugin LANGUAGES CXX)

if(NOT MSVC)
    message(FATAL_ERROR "Only MSVC is supported")
endif()

add_library(phar MODULE
    src/Handler.cpp
    src/Phar.cpp
    src/Phar.h
    src/SevenZip.h
    src/phar.def
)
target_compile_features(phar PRIVATE cxx_std_17)
target_compile_definitions(phar PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(phar PRIVATE /W4 /WX /permissive- /utf-8 /guard:cf)
target_link_options(phar PRIVATE /guard:cf)
target_link_libraries(phar PRIVATE bcrypt ole32 oleaut32)
# No dependency on the Visual C++ redistributable
set_property(TARGET phar PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

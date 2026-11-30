cmake_minimum_required(VERSION 3.16)

project(valkey_lab VERSION 1.0 LANGUAGES CXX)

if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(VALKEY_SOURCES
    src/GeneralCommands.cpp
    src/SpecializationForTheString.cpp
    src/SpecializationForTheList.cpp
    src/SpecializationForTheSet.cpp
    src/SpecializationForTheGeospatialIndex.cpp
)

add_library(valkey_lib STATIC ${VALKEY_SOURCES})
target_include_directories(valkey_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_executable(valkey main/main.cpp)
target_link_libraries(valkey PRIVATE valkey_lib)

include(CheckIPOSupported)
check_ipo_supported(RESULT IPO_SUPPORTED)
if(IPO_SUPPORTED)
    set_property(TARGET valkey_lib PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    set_property(TARGET valkey PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()

foreach(target_name valkey_lib valkey)
    target_compile_definitions(${target_name} PRIVATE
        $<$<CONFIG:Release>:NDEBUG>
    )

    target_compile_options(${target_name} PRIVATE
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Release>:-pipe>
        $<$<CONFIG:Release>:-march=native>
        $<$<CONFIG:Release>:-mtune=native>
        $<$<CONFIG:Release>:-fomit-frame-pointer>
        $<$<AND:$<CONFIG:Release>,$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>>:-funroll-loops>
        $<$<AND:$<CONFIG:Release>,$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>>:-fstrict-aliasing>
        $<$<AND:$<CONFIG:Release>,$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>>:-fvisibility=hidden>
        $<$<AND:$<CONFIG:Release>,$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>>:-fno-rtti>
        $<$<AND:$<CONFIG:Release>,$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>>:-fno-stack-protector>
        $<$<AND:$<CONFIG:Release>,$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>>:-fno-math-errno>
    )
endforeach()

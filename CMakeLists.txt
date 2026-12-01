cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(LiveCollab VERSION 1.2.0)

file(GLOB SOURCES CONFIGURE_DEPENDS src/*.cpp)
option(LIVECOLLAB_TEST "Include the automated test mode (bots)" OFF)
if (LIVECOLLAB_TEST)
    list(APPEND SOURCES src/test/test_mode.cpp)
endif()
add_library(${PROJECT_NAME} SHARED ${SOURCES})
target_link_libraries(${PROJECT_NAME} ws2_32 iphlpapi)
# net.cpp uses winsock2; Geode's precompiled header already pulls in the old windows.h
set_source_files_properties(src/net.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "Set the GEODE_SDK environment variable to the Geode SDK path")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
setup_geode_mod(${PROJECT_NAME})

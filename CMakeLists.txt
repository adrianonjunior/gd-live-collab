cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(LiveCollab VERSION 1.1.1)

file(GLOB SOURCES CONFIGURE_DEPENDS src/*.cpp)
option(LIVECOLLAB_TEST "Inclui o modo de teste automatico (bots)" OFF)
if (LIVECOLLAB_TEST)
    list(APPEND SOURCES src/test/test_mode.cpp)
endif()
add_library(${PROJECT_NAME} SHARED ${SOURCES})
target_link_libraries(${PROJECT_NAME} ws2_32 iphlpapi)
# net.cpp usa winsock2; o header pre-compilado do Geode ja puxa o windows.h antigo
set_source_files_properties(src/net.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "Defina a variavel de ambiente GEODE_SDK apontando para o Geode SDK")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
setup_geode_mod(${PROJECT_NAME})

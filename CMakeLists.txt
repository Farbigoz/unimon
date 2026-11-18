cmake_minimum_required(VERSION 3.16)

project(unimon VERSION 0.1 LANGUAGES CXX)

# C++17: общий знаменатель для Qt 5.12 (MinGW 7.3) и Qt 6.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)

option(UNIMON_BUILD_TESTS "Собирать тесты" ON)
option(UNIMON_BUILD_TOOLS "Собирать вспомогательные утилиты (имитатор)" ON)
option(UNIMON_DEPLOY_QT "Windows: копировать библиотеки Qt рядом с приложением" ON)

find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Core Gui Widgets Network SerialPort)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Core Gui Widgets Network SerialPort)
set(UNIMON_QT Qt${QT_VERSION_MAJOR})

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

function(unimon_setup_target target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

add_subdirectory(src)

if(UNIMON_BUILD_TOOLS)
    add_subdirectory(tools)
endif()

if(UNIMON_BUILD_TESTS)
    enable_testing()
    find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Test)
    add_subdirectory(tests)
endif()

cmake_minimum_required(VERSION 3.16)

project(unimon VERSION 0.1 LANGUAGES CXX)

# Подключён ли unimon чужим проектом (add_subdirectory, сабмодуль). Тогда собирается
# только библиотека unimon::engine, а глобальные настройки хоста не трогаются.
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(UNIMON_TOP_LEVEL ON)
else()
    set(UNIMON_TOP_LEVEL OFF)
endif()

option(UNIMON_BUILD_APP "Собирать приложение unimon" ${UNIMON_TOP_LEVEL})
option(UNIMON_BUILD_TESTS "Собирать тесты" ${UNIMON_TOP_LEVEL})
option(UNIMON_BUILD_TOOLS "Собирать вспомогательные утилиты (имитатор, сервер MCP)" ${UNIMON_TOP_LEVEL})
option(UNIMON_DEPLOY_QT "Windows: копировать библиотеки Qt рядом с приложением" ${UNIMON_TOP_LEVEL})
# Программе-хосту - ещё и окно графиков unimon::widgets (WaveformView) поверх unimon::engine.
option(UNIMON_BUILD_WIDGETS "Собирать для хоста окно графиков unimon::widgets" OFF)

# Окна нужны приложению, тестам (они поднимают окна) и замеру отрисовки.
if(UNIMON_BUILD_APP OR UNIMON_BUILD_TESTS OR UNIMON_BUILD_TOOLS)
    set(UNIMON_BUILD_UI ON)
else()
    set(UNIMON_BUILD_UI OFF)
endif()

if(UNIMON_TOP_LEVEL)
    # C++17: общий знаменатель для Qt 5.12 (MinGW 7.3) и Qt 6.
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()

set(_unimon_qt_components Core Network SerialPort)
if(UNIMON_BUILD_UI OR UNIMON_BUILD_WIDGETS)
    list(APPEND _unimon_qt_components Gui Widgets)
endif()

# Хост уже выбрал Qt (QT_VERSION_MAJOR задан) - берём ту же версию, иначе первую найденную.
if(NOT DEFINED QT_VERSION_MAJOR)
    find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS ${_unimon_qt_components})
endif()
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS ${_unimon_qt_components})
set(UNIMON_QT Qt${QT_VERSION_MAJOR})

function(unimon_setup_target target)
    target_compile_features(${target} PUBLIC cxx_std_17)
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

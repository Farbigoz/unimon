# Пример программы-хоста: unimon подключён как сабмодуль (здесь - каталог двумя
# уровнями выше). Собирается отдельно от unimon:
#
#   cmake -S examples/host -B build-host -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/Qt5.12.12/5.12.12/mingw73_64
#   cmake --build build-host
#
# В настоящем проекте вместо ../.. - путь к сабмодулю, например third_party/unimon.

cmake_minimum_required(VERSION 3.16)

project(unimon_host_example LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Хост сам выбирает Qt; unimon возьмёт ту же версию.
find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Core)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Core)

# Без приложения, тестов и утилит unimon собирает только библиотеку (это значения по умолчанию
# для подключённого проекта; здесь выставлены явно для наглядности).
set(UNIMON_BUILD_APP OFF CACHE BOOL "" FORCE)
set(UNIMON_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(UNIMON_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
add_subdirectory(../.. unimon)

add_executable(unimon_host_example main.cpp)
target_link_libraries(unimon_host_example PRIVATE unimon::engine)

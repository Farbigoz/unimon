# proto: разбор форматов, чистый C++ без Qt.
add_library(unimon_proto STATIC
    proto/udiagrx.cpp
    proto/udiagrx.h
    proto/hsrframe.cpp
    proto/hsrframe.h
    ${CMAKE_SOURCE_DIR}/proto/udiag/udiag.hpp
    ${CMAKE_SOURCE_DIR}/proto/udiag/udiag_frame.hpp
)
# proto/ в корне - библиотека отправителя udiag: из неё берутся константы формата.
target_include_directories(unimon_proto PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/proto)
set_target_properties(unimon_proto PROPERTIES AUTOMOC OFF)
unimon_setup_target(unimon_proto)

# core: модель данных и конвейер приёма, без GUI.
add_library(unimon_core STATIC
    core/timebase.cpp
    core/timebase.h
    core/deviceclock.cpp
    core/deviceclock.h
    core/series.cpp
    core/series.h
    core/value.h
    core/registry.cpp
    core/registry.h
    core/datagram.h
    core/ingest.cpp
    core/ingest.h
    core/trace.cpp
    core/trace.h
    core/timeformat.cpp
    core/timeformat.h
    core/marks.cpp
    core/marks.h
    core/query.cpp
    core/query.h
)
target_include_directories(unimon_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(unimon_core PUBLIC ${UNIMON_QT}::Core unimon_proto)
unimon_setup_target(unimon_core)

# io: источники данных и запись сырого потока.
add_library(unimon_io STATIC
    io/udpsource.cpp
    io/udpsource.h
    io/pcapapi.cpp
    io/pcapapi.h
    io/hsrsource.cpp
    io/hsrsource.h
    io/serialsource.cpp
    io/serialsource.h
    io/adapterwatcher.cpp
    io/adapterwatcher.h
    io/recorder.cpp
    io/recorder.h
    io/mcpserver.cpp
    io/mcpserver.h
)
target_include_directories(unimon_io PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(unimon_io PUBLIC ${UNIMON_QT}::Core ${UNIMON_QT}::Network ${UNIMON_QT}::SerialPort unimon_core)
if(WIN32)
    target_link_libraries(unimon_io PRIVATE ws2_32)
endif()
unimon_setup_target(unimon_io)

# ui: окна приложения. Отдельной библиотекой, чтобы их можно было поднять в тестах.
add_library(unimon_ui STATIC
    app/engine.cpp
    app/engine.h
    app/icons.cpp
    app/icons.h
    app/mainwindow.cpp
    app/mainwindow.h
    app/markspanel.cpp
    app/markspanel.h
    app/plottab.cpp
    app/plottab.h
    app/waveformview.cpp
    app/waveformview.h
    app/signaltreemodel.cpp
    app/signaltreemodel.h
    app/theme.cpp
    app/theme.h
    app/sourcespanel.cpp
    app/sourcespanel.h
    app/traceconfig.h
    app/workspace.cpp
    app/workspace.h
)
target_include_directories(unimon_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(unimon_ui PUBLIC ${UNIMON_QT}::Widgets unimon_io)
unimon_setup_target(unimon_ui)

if(WIN32)
    add_executable(unimon WIN32 app/main.cpp)
else()
    add_executable(unimon app/main.cpp)
endif()
target_link_libraries(unimon PRIVATE unimon_ui)
unimon_setup_target(unimon)

if(WIN32 AND UNIMON_DEPLOY_QT)
    get_target_property(_unimon_qmake ${UNIMON_QT}::qmake IMPORTED_LOCATION)
    get_filename_component(_unimon_qt_bin "${_unimon_qmake}" DIRECTORY)
    find_program(UNIMON_WINDEPLOYQT NAMES windeployqt HINTS "${_unimon_qt_bin}" NO_DEFAULT_PATH)

    if(UNIMON_WINDEPLOYQT)
        add_custom_command(TARGET unimon POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E env "PATH=${_unimon_qt_bin};$ENV{PATH}"
                "${UNIMON_WINDEPLOYQT}" --no-translations --compiler-runtime "$<TARGET_FILE:unimon>"
            COMMENT "Копирование библиотек Qt"
            VERBATIM
        )
    else()
        message(WARNING "windeployqt не найден: библиотеки Qt рядом с unimon скопированы не будут")
    endif()
endif()

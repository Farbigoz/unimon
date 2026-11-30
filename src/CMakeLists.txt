# Заголовки подключаются с префиксом: #include "unimon/core/registry.h".
set(UNIMON_SRC ${CMAKE_CURRENT_SOURCE_DIR}/unimon)

# proto: разбор форматов, чистый C++ без Qt.
add_library(unimon_proto STATIC
    unimon/proto/udiagrx.cpp
    unimon/proto/udiagrx.h
    unimon/proto/hsrframe.cpp
    unimon/proto/hsrframe.h
    ${PROJECT_SOURCE_DIR}/proto/udiag/udiag.hpp
    ${PROJECT_SOURCE_DIR}/proto/udiag/udiag_frame.hpp
)
# proto/ в корне - библиотека отправителя udiag: из неё берутся константы формата.
target_include_directories(unimon_proto PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/proto)
unimon_setup_target(unimon_proto)
add_library(unimon::proto ALIAS unimon_proto)

# core: модель данных и конвейер приёма, без GUI.
add_library(unimon_core STATIC
    unimon/core/timebase.cpp
    unimon/core/timebase.h
    unimon/core/deviceclock.cpp
    unimon/core/deviceclock.h
    unimon/core/series.cpp
    unimon/core/series.h
    unimon/core/value.h
    unimon/core/registry.cpp
    unimon/core/registry.h
    unimon/core/datagram.h
    unimon/core/ingest.cpp
    unimon/core/ingest.h
    unimon/core/trace.cpp
    unimon/core/trace.h
    unimon/core/timeformat.cpp
    unimon/core/timeformat.h
    unimon/core/marks.cpp
    unimon/core/marks.h
    unimon/core/csvexport.cpp
    unimon/core/csvexport.h
    unimon/core/hostfeed.cpp
    unimon/core/hostfeed.h
)
target_link_libraries(unimon_core PUBLIC ${UNIMON_QT}::Core unimon_proto)
set_target_properties(unimon_core PROPERTIES AUTOMOC ON)
unimon_setup_target(unimon_core)
add_library(unimon::core ALIAS unimon_core)

# io: источники данных и запись сырого потока.
add_library(unimon_io STATIC
    unimon/io/udpsource.cpp
    unimon/io/udpsource.h
    unimon/io/pcapapi.cpp
    unimon/io/pcapapi.h
    unimon/io/hsrsource.cpp
    unimon/io/hsrsource.h
    unimon/io/serialsource.cpp
    unimon/io/serialsource.h
    unimon/io/adapterwatcher.cpp
    unimon/io/adapterwatcher.h
    unimon/io/recorder.cpp
    unimon/io/recorder.h
    unimon/io/archivewriter.cpp
    unimon/io/archivewriter.h
    unimon/io/archivefolder.cpp
    unimon/io/archivefolder.h
    unimon/io/partindex.cpp
    unimon/io/partindex.h
    unimon/io/archivereader.cpp
    unimon/io/archivereader.h
    unimon/io/sourceset.cpp
    unimon/io/sourceset.h
)
target_link_libraries(unimon_io PUBLIC ${UNIMON_QT}::Core ${UNIMON_QT}::Network ${UNIMON_QT}::SerialPort unimon_core)
if(WIN32)
    target_link_libraries(unimon_io PRIVATE ws2_32)
endif()
set_target_properties(unimon_io PROPERTIES AUTOMOC ON)
unimon_setup_target(unimon_io)
add_library(unimon::io ALIAS unimon_io)

# engine: то, что подключает программа-хост. Захват unimon (Engine), живой монитор
# и воспроизведение архива. Без окон и без сервера MCP.
add_library(unimon_engine STATIC
    unimon/engine/engine.cpp
    unimon/engine/engine.h
    unimon/engine/stateview.cpp
    unimon/engine/stateview.h
    unimon/engine/monitor.cpp
    unimon/engine/monitor.h
    unimon/engine/player.cpp
    unimon/engine/player.h
)
target_link_libraries(unimon_engine PUBLIC unimon_io)
set_target_properties(unimon_engine PROPERTIES AUTOMOC ON)
unimon_setup_target(unimon_engine)
add_library(unimon::engine ALIAS unimon_engine)

# agent: доступ ИИ-агента к захвату (инструменты и сервер MCP). Только для unimon и
# unimon_mcp: в библиотеку для хоста не входит.
if(UNIMON_BUILD_UI OR UNIMON_BUILD_TOOLS)
    add_library(unimon_agent STATIC
        unimon/agent/query.cpp
        unimon/agent/query.h
        unimon/agent/mcpserver.cpp
        unimon/agent/mcpserver.h
    )
    target_link_libraries(unimon_agent PUBLIC ${UNIMON_QT}::Core ${UNIMON_QT}::Network unimon_io)
    set_target_properties(unimon_agent PROPERTIES AUTOMOC ON)
    unimon_setup_target(unimon_agent)
endif()

if(NOT UNIMON_BUILD_UI AND NOT UNIMON_BUILD_WIDGETS)
    return()
endif()

# widgets: окно графиков (WaveformView) со всем, что ему нужно. Его подключает и
# программа-хост (UNIMON_BUILD_WIDGETS) - без остальных окон unimon и сервера MCP.
add_library(unimon_widgets STATIC
    unimon/app/archiveview.cpp
    unimon/app/archiveview.h
    unimon/app/timeaxis.cpp
    unimon/app/timeaxis.h
    unimon/app/traceconfig.h
    unimon/app/tracelayout.cpp
    unimon/app/tracelayout.h
    unimon/app/uiscale.cpp
    unimon/app/uiscale.h
    unimon/app/valuequery.cpp
    unimon/app/valuequery.h
    unimon/app/waveformview.cpp
    unimon/app/waveformview.h
    unimon/app/waveformview_p.h
    unimon/app/waveformarchive.cpp
    unimon/app/waveforminput.cpp
    unimon/app/waveformmeasure.cpp
    unimon/app/waveformmenus.cpp
    unimon/app/waveformpaint.cpp
)
target_link_libraries(unimon_widgets PUBLIC ${UNIMON_QT}::Widgets unimon_engine)
set_target_properties(unimon_widgets PROPERTIES AUTOMOC ON)
unimon_setup_target(unimon_widgets)
add_library(unimon::widgets ALIAS unimon_widgets)

if(NOT UNIMON_BUILD_UI)
    return()
endif()

# ui: окна приложения. Отдельной библиотекой, чтобы их можно было поднять в тестах.
add_library(unimon_ui STATIC
    unimon/app/exportdialog.cpp
    unimon/app/exportdialog.h
    unimon/app/icons.cpp
    unimon/app/icons.h
    unimon/app/mainwindow.cpp
    unimon/app/mainwindow.h
    unimon/app/markspanel.cpp
    unimon/app/markspanel.h
    unimon/app/plottab.cpp
    unimon/app/recordingdialog.cpp
    unimon/app/recordingdialog.h
    unimon/app/plottab.h
    unimon/app/signaltreemodel.cpp
    unimon/app/signaltreemodel.h
    unimon/app/theme.cpp
    unimon/app/theme.h
    unimon/app/sourcespanel.cpp
    unimon/app/sourcespanel.h
    unimon/app/workspace.cpp
    unimon/app/workspace.h
)
target_link_libraries(unimon_ui PUBLIC unimon_widgets unimon_agent)
set_target_properties(unimon_ui PROPERTIES AUTOMOC ON)
unimon_setup_target(unimon_ui)

if(NOT UNIMON_BUILD_APP)
    return()
endif()

if(WIN32)
    add_executable(unimon WIN32 main.cpp)
else()
    add_executable(unimon main.cpp)
endif()
target_link_libraries(unimon PRIVATE unimon_ui)
set_target_properties(unimon PROPERTIES AUTOMOC ON)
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

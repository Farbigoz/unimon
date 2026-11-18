# Имитатор устройств: шлёт поток udiag, чтобы проверять программу без железа.
add_executable(udiag_sim udiag_sim.cpp)
target_include_directories(udiag_sim PRIVATE ${CMAKE_SOURCE_DIR}/proto)
target_link_libraries(udiag_sim PRIVATE ${UNIMON_QT}::Core ${UNIMON_QT}::Network ${UNIMON_QT}::SerialPort unimon_io)
set_target_properties(udiag_sim PROPERTIES AUTOMOC OFF)
unimon_setup_target(udiag_sim)

# Пример встраивания библиотеки udiag: собирается, чтобы не разойтись с библиотекой.
add_executable(udiag_example ${CMAKE_SOURCE_DIR}/proto/example/example.cpp)
target_include_directories(udiag_example PRIVATE ${CMAKE_SOURCE_DIR}/proto)
set_target_properties(udiag_example PROPERTIES AUTOMOC OFF)
unimon_setup_target(udiag_example)

# Замер работы на большом захвате: время открытия, память, отрисовка.
add_executable(capture_bench capture_bench.cpp)
target_link_libraries(capture_bench PRIVATE unimon_ui)
if(WIN32)
    target_link_libraries(capture_bench PRIVATE psapi)
endif()
set_target_properties(capture_bench PROPERTIES AUTOMOC OFF)
unimon_setup_target(capture_bench)

# Сервер MCP без окна: тот же доступ агента к захвату, но для файла и без unimon.
add_executable(unimon_mcp unimon_mcp.cpp)
target_link_libraries(unimon_mcp PRIVATE unimon_ui)
set_target_properties(unimon_mcp PROPERTIES AUTOMOC OFF)
unimon_setup_target(unimon_mcp)

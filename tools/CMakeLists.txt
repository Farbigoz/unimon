# Имитатор устройств: шлёт поток udiag, чтобы проверять программу без железа.
add_executable(udiag_sim udiag_sim.cpp)
target_include_directories(udiag_sim PRIVATE ${PROJECT_SOURCE_DIR}/proto)
target_link_libraries(udiag_sim PRIVATE ${UNIMON_QT}::Core ${UNIMON_QT}::Network ${UNIMON_QT}::SerialPort unimon_io)
unimon_setup_target(udiag_sim)

# Пример встраивания библиотеки udiag: собирается, чтобы не разойтись с библиотекой.
add_executable(udiag_example ${PROJECT_SOURCE_DIR}/proto/example/example.cpp)
target_include_directories(udiag_example PRIVATE ${PROJECT_SOURCE_DIR}/proto)
unimon_setup_target(udiag_example)

# Сервер MCP без окна: тот же доступ агента к захвату, но для файла и без unimon.
add_executable(unimon_mcp unimon_mcp.cpp)
target_link_libraries(unimon_mcp PRIVATE unimon_engine unimon_agent)
unimon_setup_target(unimon_mcp)

# Перевод файлов захвата в UMREC2 (блоки со сжатием); несколько файлов - в один.
add_executable(umrec_convert umrec_convert.cpp)
target_link_libraries(umrec_convert PRIVATE ${UNIMON_QT}::Core unimon_io)
unimon_setup_target(umrec_convert)

# Замер работы на большом захвате: время открытия, память, отрисовка.
add_executable(capture_bench capture_bench.cpp)
target_link_libraries(capture_bench PRIVATE unimon_ui)
if(WIN32)
    target_link_libraries(capture_bench PRIVATE psapi)
endif()
unimon_setup_target(capture_bench)

# Имитатор устройств: шлёт поток udiag, чтобы проверять программу без железа.
add_executable(udiag_sim udiag_sim.cpp)
target_include_directories(udiag_sim PRIVATE ${CMAKE_SOURCE_DIR}/proto)
target_link_libraries(udiag_sim PRIVATE ${UNIMON_QT}::Core ${UNIMON_QT}::Network)
set_target_properties(udiag_sim PROPERTIES AUTOMOC OFF)
unimon_setup_target(udiag_sim)

# Пример встраивания библиотеки udiag: собирается, чтобы не разойтись с библиотекой.
add_executable(udiag_example ${CMAKE_SOURCE_DIR}/proto/example/example.cpp)
target_include_directories(udiag_example PRIVATE ${CMAKE_SOURCE_DIR}/proto)
set_target_properties(udiag_example PROPERTIES AUTOMOC OFF)
unimon_setup_target(udiag_example)

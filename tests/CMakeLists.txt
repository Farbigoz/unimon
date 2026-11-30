# Тесты QtTest объявляют классы с Q_OBJECT прямо в .cpp.
set(CMAKE_AUTOMOC ON)

get_target_property(_unimon_qmake ${UNIMON_QT}::qmake IMPORTED_LOCATION)
get_filename_component(_unimon_qt_bin "${_unimon_qmake}" DIRECTORY)

# Тесты окон сверяют пиксели и ширину текста, а окно теста открывается то на мониторе 100%,
# то на мониторе 175%. Масштаб Qt выключен, а на Windows процесс не учитывает DPI монитора
# (dpiawareness=0): шрифты и размеры на любом мониторе - как при 96 dpi. Свой QT_QPA_PLATFORM
# (например, offscreen), заданный при настройке сборки, не перекрывается.
set(UNIMON_TEST_ENVIRONMENT QT_SCALE_FACTOR=1 QT_AUTO_SCREEN_SCALE_FACTOR=0 QT_ENABLE_HIGHDPI_SCALING=0)
if(WIN32 AND NOT DEFINED ENV{QT_QPA_PLATFORM})
    list(APPEND UNIMON_TEST_ENVIRONMENT QT_QPA_PLATFORM=windows:dpiawareness=0)
endif()

function(unimon_add_test name)
    add_executable(${name} ${name}.cpp testschema.h testcapture.h testarchive.h)
    target_link_libraries(${name} PRIVATE ${UNIMON_QT}::Test unimon_ui)
    unimon_setup_target(${name})
    add_test(NAME ${name} COMMAND ${name})
    set_property(TEST ${name} PROPERTY ENVIRONMENT ${UNIMON_TEST_ENVIRONMENT})

    # Windows: тестам нужны библиотеки Qt, а рядом с ними их может не быть.
    if(WIN32 AND NOT CMAKE_VERSION VERSION_LESS 3.22)
        set_property(TEST ${name} PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_unimon_qt_bin}")
    endif()
endfunction()

# Разбор udiag проверяется против библиотеки отправителя; от остальной программы не зависит.
add_executable(tst_udiag tst_udiag.cpp)
target_link_libraries(tst_udiag PRIVATE ${UNIMON_QT}::Test unimon_proto)
unimon_setup_target(tst_udiag)
add_test(NAME tst_udiag COMMAND tst_udiag)
if(WIN32 AND NOT CMAKE_VERSION VERSION_LESS 3.22)
    set_property(TEST tst_udiag PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_unimon_qt_bin}")
endif()

unimon_add_test(tst_hsrframe)
unimon_add_test(tst_deviceclock)
unimon_add_test(tst_ingest)
unimon_add_test(tst_hostfeed)
unimon_add_test(tst_recorder)
unimon_add_test(tst_trace)
unimon_add_test(tst_timeformat)
unimon_add_test(tst_waveformview)
unimon_add_test(tst_tracelayout)
unimon_add_test(tst_timeaxis)
unimon_add_test(tst_workspace)
unimon_add_test(tst_signaltree)
unimon_add_test(tst_engine)
unimon_add_test(tst_adapterwatcher)
unimon_add_test(tst_mainwindow)
unimon_add_test(tst_marks)
unimon_add_test(tst_markspanel)
unimon_add_test(tst_query)
unimon_add_test(tst_mcpserver)
unimon_add_test(tst_serialsource)
unimon_add_test(tst_monitor)
unimon_add_test(tst_player)
unimon_add_test(tst_sourceset)
unimon_add_test(tst_csvexport)
unimon_add_test(tst_multicapture)
unimon_add_test(tst_archivefolder)
unimon_add_test(tst_partindex)
unimon_add_test(tst_archivereader)
unimon_add_test(tst_archiveview)

# Тесты окон делят буфер обмена, фокус и указатель мыши: параллельно друг с другом они
# мешают друг другу (подсказки, ссылки в буфере). С остальными тестами идут параллельно.
set_tests_properties(tst_waveformview tst_mainwindow tst_markspanel tst_archiveview PROPERTIES RESOURCE_LOCK desktop)

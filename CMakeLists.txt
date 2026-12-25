cmake_minimum_required(VERSION 3.21)
project(LibreEchem VERSION 0.7.50 LANGUAGES CXX)

# LibreEchem: open software for electrochemistry. So far: DTA Converter (Gamry .DTA -> Excel/CSV).
# Layout:  src/core  data files and their export (Qt Core): shared with the coming LibreEchem program
#          src/cli   dtaconvert (command line)      src/gui  DTA Converter (Qt Widgets)
#          tests     QtTest unit tests (public sample files in tests/data)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.2 REQUIRED COMPONENTS Core)

add_compile_definitions(LIBREECHEM_VERSION="${PROJECT_VERSION}")
if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8)
  add_compile_definitions(NOMINMAX)
else()
  add_compile_options(-Wall -Wextra)
endif()

file(GLOB CORE_SOURCES CONFIGURE_DEPENDS src/core/*.cpp src/core/*.h)
add_library(echem_core STATIC ${CORE_SOURCES})
target_include_directories(echem_core PUBLIC src)
target_link_libraries(echem_core PUBLIC Qt6::Core)
if(WIN32)
  target_link_libraries(echem_core PUBLIC setupapi iphlpapi advapi32)
else()
  if(APPLE)   # the USB thermometer
    target_link_libraries(echem_core PUBLIC "-framework IOKit" "-framework CoreFoundation")
  endif()
  # libpcap is loaded at run time (dlopen) for listening to the cycler; no build-time dependency
  target_link_libraries(echem_core PUBLIC ${CMAKE_DL_LIBS})
endif()

add_executable(dtaconvert src/cli/main.cpp)
target_link_libraries(dtaconvert PRIVATE echem_core)
add_executable(echemcheck src/cli/check.cpp src/cli/checkextra.cpp)
target_link_libraries(echemcheck PRIVATE echem_core)
add_executable(cyclecheck src/cli/cyclecheck.cpp)
target_link_libraries(cyclecheck PRIVATE echem_core)
add_executable(g1010probe src/cli/g1010probe.cpp)
target_link_libraries(g1010probe PRIVATE echem_core)
add_executable(g1010run src/cli/g1010run.cpp)
target_link_libraries(g1010run PRIVATE echem_core)

option(LIBREECHEM_GUI "Build the graphical program" ON)
if(LIBREECHEM_GUI)
  find_package(Qt6 REQUIRED COMPONENTS Widgets Network)
  file(GLOB GUI_SOURCES CONFIGURE_DEPENDS src/gui/*.cpp src/gui/*.h)
  qt_add_executable(dta-converter WIN32 MACOSX_BUNDLE ${GUI_SOURCES})
  qt_add_resources(dta-converter icon PREFIX "/" BASE resources FILES resources/icon.png)
  target_link_libraries(dta-converter PRIVATE echem_core Qt6::Widgets)
  set_target_properties(dta-converter PROPERTIES OUTPUT_NAME DTAConverter)
  file(GLOB APP_SOURCES CONFIGURE_DEPENDS src/app/*.cpp src/app/*.h)
  qt_add_executable(libreechem WIN32 MACOSX_BUNDLE ${APP_SOURCES})
  qt_add_resources(libreechem appicon PREFIX "/" BASE resources FILES resources/icon.png resources/theme.qss resources/chevron.png
                   resources/fonts/Inter-Regular.ttf resources/fonts/Inter-Medium.ttf resources/fonts/Inter-SemiBold.ttf
                   resources/fonts/Inter-Bold.ttf resources/fonts/JetBrainsMono-Regular.ttf resources/fonts/JetBrainsMono-SemiBold.ttf)
  file(GLOB HELP_PAGES CONFIGURE_DEPENDS src/app/help/*.html)
  qt_add_resources(libreechem help PREFIX "/help" BASE src/app/help FILES ${HELP_PAGES})
  target_link_libraries(libreechem PRIVATE echem_core Qt6::Widgets Qt6::Network)
  set_target_properties(libreechem PROPERTIES OUTPUT_NAME LibreEchem)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(libreechem PRIVATE -Wno-missing-field-initializers)   # View{...}, Series{...} leave the rest default
  endif()
  # LibreCycler: battery cycling; shares the core and the plot, theme and number formatting with LibreEchem
  file(GLOB CYCLER_SOURCES CONFIGURE_DEPENDS src/cycler/*.cpp src/cycler/*.h)
  qt_add_executable(librecycler WIN32 MACOSX_BUNDLE ${CYCLER_SOURCES} src/app/instrumentmenu.h src/app/plot.cpp src/app/plot.h src/app/sispinbox.cpp src/app/sispinbox.h src/app/theme.cpp
                    src/app/theme.h src/app/thermo.cpp src/app/thermo.h src/app/format.cpp src/app/format.h)
  qt_add_resources(librecycler cyclericon PREFIX "/" BASE resources/cycler FILES resources/cycler/icon.png)
  set(CYCLER_THEME resources/theme.qss resources/chevron.png
      resources/fonts/Inter-Regular.ttf resources/fonts/Inter-Medium.ttf resources/fonts/Inter-SemiBold.ttf
      resources/fonts/Inter-Bold.ttf resources/fonts/JetBrainsMono-Regular.ttf resources/fonts/JetBrainsMono-SemiBold.ttf)
  qt_add_resources(librecycler cyclertheme PREFIX "/" BASE resources FILES ${CYCLER_THEME})
  file(GLOB CYCLER_HELP CONFIGURE_DEPENDS src/cycler/help/*.html)
  qt_add_resources(librecycler cyclerhelp PREFIX "/help" BASE src/cycler/help FILES ${CYCLER_HELP})
  target_link_libraries(librecycler PRIVATE echem_core Qt6::Widgets Qt6::Network)
  add_executable(librecycler-cli src/cli/cyclerremote.cpp src/cycler/remoteclient.h)   # drives the open window
  target_link_libraries(librecycler-cli PRIVATE Qt6::Core Qt6::Network)
  target_include_directories(librecycler-cli PRIVATE src)
  set_target_properties(librecycler PROPERTIES OUTPUT_NAME LibreCycler)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(librecycler PRIVATE -Wno-missing-field-initializers)
  endif()
endif()

include(cmake/Install.cmake)

enable_testing()
find_package(Qt6 REQUIRED COMPONENTS Test)
file(GLOB TEST_SOURCES CONFIGURE_DEPENDS tests/test_*.cpp)
foreach(src ${TEST_SOURCES})
  get_filename_component(name ${src} NAME_WE)
  add_executable(${name} ${src})
  target_link_libraries(${name} PRIVATE echem_core Qt6::Test)
  target_compile_definitions(${name} PRIVATE TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
  add_test(NAME ${name} COMMAND ${name})
endforeach()
if(LIBREECHEM_GUI)   # the windows themselves (without a screen)
  set(ECHEM_WINDOW ${APP_SOURCES})
  list(FILTER ECHEM_WINDOW EXCLUDE REGEX "/main\\.cpp$")
  add_executable(test_echemwindow tests/gui/test_echemwindow.cpp ${ECHEM_WINDOW})
  qt_add_resources(test_echemwindow echemwindowtheme PREFIX "/" BASE resources FILES resources/icon.png resources/theme.qss resources/chevron.png
                   resources/fonts/Inter-Regular.ttf resources/fonts/Inter-Medium.ttf resources/fonts/Inter-SemiBold.ttf
                   resources/fonts/Inter-Bold.ttf resources/fonts/JetBrainsMono-Regular.ttf resources/fonts/JetBrainsMono-SemiBold.ttf)
  target_link_libraries(test_echemwindow PRIVATE echem_core Qt6::Widgets Qt6::Network Qt6::Test)
  set(CYCLER_WINDOW ${CYCLER_SOURCES})
  list(FILTER CYCLER_WINDOW EXCLUDE REGEX "/main\\.cpp$")
  add_executable(test_cyclerwindow tests/gui/test_cyclerwindow.cpp ${CYCLER_WINDOW} src/app/instrumentmenu.h src/app/plot.cpp src/app/plot.h
                 src/app/sispinbox.cpp src/app/sispinbox.h src/app/theme.cpp src/app/theme.h src/app/thermo.cpp src/app/thermo.h src/app/format.cpp src/app/format.h)
  target_link_libraries(test_cyclerwindow PRIVATE echem_core Qt6::Widgets Qt6::Network Qt6::Test)
  qt_add_resources(test_cyclerwindow testcyclericon PREFIX "/" BASE resources/cycler FILES resources/cycler/icon.png)
  qt_add_resources(test_cyclerwindow testcyclertheme PREFIX "/" BASE resources FILES ${CYCLER_THEME})
  foreach(name test_echemwindow test_cyclerwindow)
    target_compile_definitions(${name} PRIVATE TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
      target_compile_options(${name} PRIVATE -Wno-missing-field-initializers)
    endif()
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=1200000")   # ms; every width of the window on a slow computer
  endforeach()
endif()

cmake_minimum_required(VERSION 3.21)
project(LibreEchem VERSION 0.8.9 LANGUAGES CXX)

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
  # a value read and changed in one expression gives different results on gcc, clang and MSVC: refuse it
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options(-Werror=unsequenced)
  else()
    add_compile_options(-Werror=sequence-point)
  endif()
endif()

file(GLOB CORE_SOURCES CONFIGURE_DEPENDS src/core/*.cpp src/core/*.h)
add_library(echem_core STATIC ${CORE_SOURCES})
target_include_directories(echem_core PUBLIC src)
target_link_libraries(echem_core PUBLIC Qt6::Core)
if(WIN32)
  target_link_libraries(echem_core PUBLIC setupapi advapi32)
else()
  if(APPLE)   # the USB thermometer
    target_link_libraries(echem_core PUBLIC "-framework IOKit" "-framework CoreFoundation")
  endif()
  target_link_libraries(echem_core PUBLIC ${CMAKE_DL_LIBS})
endif()

add_executable(dtaconvert src/cli/main.cpp)
target_link_libraries(dtaconvert PRIVATE echem_core)
add_executable(echemcheck src/cli/check.cpp src/cli/checkextra.cpp)
target_link_libraries(echemcheck PRIVATE echem_core)
add_executable(g1010probe src/cli/g1010probe.cpp)
target_link_libraries(g1010probe PRIVATE echem_core)
add_executable(g1010run src/cli/g1010run.cpp)
target_link_libraries(g1010run PRIVATE echem_core)

option(LIBREECHEM_GUI "Build the graphical program" ON)
if(LIBREECHEM_GUI)
  find_package(Qt6 REQUIRED COMPONENTS Widgets Network)
  add_executable(libreechem-cli src/cli/remotecli.cpp)   # drives the open window; a console program on Windows
  target_include_directories(libreechem-cli PRIVATE src)
  target_link_libraries(libreechem-cli PRIVATE Qt6::Core Qt6::Network)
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
  if(name STREQUAL "test_clinumber")   # runs the command-line programs
    target_compile_definitions(${name} PRIVATE ECHEMCHECK="$<TARGET_FILE:echemcheck>" G1010RUN="$<TARGET_FILE:g1010run>" G1010PROBE="$<TARGET_FILE:g1010probe>")
    add_dependencies(${name} echemcheck g1010run g1010probe)
  endif()
  add_test(NAME ${name} COMMAND ${name})
endforeach()
add_executable(study_cv EXCLUDE_FROM_ALL tests/study_cv.cpp)   # accuracy on calculated voltammograms
target_link_libraries(study_cv PRIVATE echem_core)
add_executable(study_methods EXCLUDE_FROM_ALL tests/study_methods.cpp)   # corrosion, relaxation times, peaks
target_link_libraries(study_methods PRIVATE echem_core)
if(LIBREECHEM_GUI)   # the windows themselves (without a screen)
  set(ECHEM_WINDOW ${APP_SOURCES})
  list(FILTER ECHEM_WINDOW EXCLUDE REGEX "/main\\.cpp$")
  add_library(echem_window OBJECT ${ECHEM_WINDOW})   # compiled once for both tests
  target_link_libraries(echem_window PUBLIC echem_core Qt6::Widgets Qt6::Network)
  foreach(name test_echemwindow test_commands)
  add_executable(${name} tests/gui/${name}.cpp $<TARGET_OBJECTS:echem_window>)
  qt_add_resources(${name} ${name}theme PREFIX "/" BASE resources FILES resources/icon.png resources/theme.qss resources/chevron.png
                   resources/fonts/Inter-Regular.ttf resources/fonts/Inter-Medium.ttf resources/fonts/Inter-SemiBold.ttf
                   resources/fonts/Inter-Bold.ttf resources/fonts/JetBrainsMono-Regular.ttf resources/fonts/JetBrainsMono-SemiBold.ttf)
  target_link_libraries(${name} PRIVATE echem_core Qt6::Widgets Qt6::Network Qt6::Test)
    target_compile_definitions(${name} PRIVATE TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
      target_compile_options(${name} PRIVATE -Wno-missing-field-initializers)
    endif()
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=1200000")   # ms; every width of the window on a slow computer
  endforeach()
  # the program itself: listens from the start, libreechem-cli and LibreEchem --remote reach it
  add_executable(test_remotestart tests/gui/test_remotestart.cpp)
  target_link_libraries(test_remotestart PRIVATE Qt6::Core Qt6::Test)
  target_compile_definitions(test_remotestart PRIVATE LIBREECHEM_EXE="$<TARGET_FILE:libreechem>" CLI_EXE="$<TARGET_FILE:libreechem-cli>")
  add_dependencies(test_remotestart libreechem libreechem-cli)
  add_test(NAME test_remotestart COMMAND test_remotestart)
endif()

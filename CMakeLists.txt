cmake_minimum_required(VERSION 3.21)
project(LibreUVVis VERSION 0.8.11 LANGUAGES CXX)

# LibreUVVis: one program for the lab's UV/Vis spectrophotometers (PerkinElmer Lambda 750/900, Shimadzu UV-2101PC).
# Layout:  src/core  library: drivers, simulators, traffic log, session, local API (Qt Core, SerialPort, Network)
#          src/cli   libreuvvis-cli (LibreUVVisCLI): JSON command line, also a client of a running program
#          src/gui   Qt Widgets program
#          tests     QtTest unit and end-to-end tests (simulators, synthetic fixtures only)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

option(LIBREUVVIS_GUI "Build the graphical program" ON)
option(LIBREUVVIS_TESTS "Build the tests" ON)

find_package(Qt6 6.2 REQUIRED COMPONENTS Core SerialPort Network)

add_compile_definitions(LIBREUVVIS_VERSION="${PROJECT_VERSION}")
if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8)
  add_compile_definitions(_USE_MATH_DEFINES NOMINMAX)
else()
  add_compile_options(-Wall -Wextra)
endif()

# ---- library
file(GLOB_RECURSE CORE_SOURCES CONFIGURE_DEPENDS src/core/*.cpp src/core/*.h)
add_library(libreuvvis_core STATIC ${CORE_SOURCES})
target_include_directories(libreuvvis_core PUBLIC src)
target_link_libraries(libreuvvis_core PUBLIC Qt6::Core Qt6::SerialPort Qt6::Network)
# the git commit, for the troubleshooting log (configure runs again after each commit)
execute_process(COMMAND git rev-parse --short HEAD WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                OUTPUT_VARIABLE LIBREUVVIS_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT LIBREUVVIS_COMMIT)
  set(LIBREUVVIS_COMMIT unknown)
endif()
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/.git/logs/HEAD)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/.git/logs/HEAD)
endif()
set_source_files_properties(src/core/applog.cpp PROPERTIES COMPILE_DEFINITIONS LIBREUVVIS_COMMIT="${LIBREUVVIS_COMMIT}")

# ---- command line
add_executable(libreuvvis-cli src/cli/main.cpp)
target_link_libraries(libreuvvis-cli PRIVATE libreuvvis_core)
set_target_properties(libreuvvis-cli PROPERTIES OUTPUT_NAME LibreUVVisCLI)

# ---- GUI
if(LIBREUVVIS_GUI)
  find_package(Qt6 REQUIRED COMPONENTS Gui Widgets)
  file(GLOB GUI_SOURCES CONFIGURE_DEPENDS src/gui/*.cpp src/gui/*.h)
  qt_add_executable(libreuvvis-gui WIN32 MACOSX_BUNDLE ${GUI_SOURCES})
  # the icon, the stylesheet, and the bundled fonts (Inter, JetBrains Mono: SIL Open Font License 1.1)
  qt_add_resources(libreuvvis-gui icon PREFIX "/" BASE resources FILES resources/icon.png resources/icon-small.png resources/theme.qss resources/chevron.png resources/check.png resources/help/instructions.html resources/help/methods.html
                   resources/fonts/Inter-Regular.ttf resources/fonts/Inter-Medium.ttf resources/fonts/Inter-SemiBold.ttf
                   resources/fonts/Inter-Bold.ttf resources/fonts/JetBrainsMono-Regular.ttf
                   resources/fonts/JetBrainsMono-SemiBold.ttf resources/fonts/Inter-OFL.txt
                   resources/fonts/JetBrainsMono-OFL.txt)
  target_link_libraries(libreuvvis-gui PRIVATE libreuvvis_core Qt6::Gui Qt6::Widgets)
  set_target_properties(libreuvvis-gui PROPERTIES OUTPUT_NAME LibreUVVis)
endif()

include(cmake/Install.cmake)

# ---- tests
if(LIBREUVVIS_TESTS)
  enable_testing()
  find_package(Qt6 REQUIRED COMPONENTS Test)
  file(GLOB TEST_SOURCES CONFIGURE_DEPENDS tests/test_*.cpp)
  foreach(src ${TEST_SOURCES})
    get_filename_component(name ${src} NAME_WE)
    if((name STREQUAL "test_logging" OR name STREQUAL "test_dialogs" OR name STREQUAL "test_window") AND NOT LIBREUVVIS_GUI)
      continue()   # they drive GUI code
    endif()
    add_executable(${name} ${src})
    target_link_libraries(${name} PRIVATE libreuvvis_core Qt6::Test)
    if(name STREQUAL "test_logging")
      target_sources(${name} PRIVATE src/gui/uilog.cpp)
      target_link_libraries(${name} PRIVATE Qt6::Widgets)
    endif()
    if(name STREQUAL "test_dialogs")
      target_sources(${name} PRIVATE src/gui/dialogs.cpp src/gui/dialogs.h src/gui/plotstylebar.cpp src/gui/plotstylebar.h)
      target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
      target_link_libraries(${name} PRIVATE Qt6::Widgets)
    endif()
    if(name STREQUAL "test_window")   # the whole window, without a screen
      qt_add_resources(${name} help PREFIX "/" BASE resources FILES resources/help/instructions.html resources/help/methods.html)
      set(WINDOW_SOURCES ${GUI_SOURCES})
      list(FILTER WINDOW_SOURCES EXCLUDE REGEX "/main\\.cpp$")
      target_sources(${name} PRIVATE ${WINDOW_SOURCES})
      target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
      target_link_libraries(${name} PRIVATE Qt6::Gui Qt6::Widgets)
    endif()
    target_compile_definitions(${name} PRIVATE TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
                               CLI_PATH="$<TARGET_FILE:libreuvvis-cli>")
    add_dependencies(${name} libreuvvis-cli)
    if(name STREQUAL "test_multiuser" AND LIBREUVVIS_GUI)
      target_compile_definitions(${name} PRIVATE GUI_PATH="$<TARGET_FILE:libreuvvis-gui>")
      add_dependencies(${name} libreuvvis-gui)
    endif()
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  endforeach()
endif()

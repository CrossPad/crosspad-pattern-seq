# Host test for the Sequencer's screen, no board. Build and run:
#   cmake -S tests -B tests/build && cmake --build tests/build && ctest --test-dir tests/build
# seq_grid_cycle_test: seq_editor.cpp on LVGL with a buffer for a display and a
# scripted finger, over crosspad-core's own pattern sequencer and transport:
# the GRID key goes through every resolution of its table.
# seq_hold_test: what a tap and a hold of the green row's keys do.
# seq_step_grid_test: STEP's sixteen keys at each GRID value -- a note on any
# step is selected, framed, nudged and changed in velocity.
# seq_back_test: the whole app (SequencerApp.cpp too) on crosspad-gui itself:
# the power button's click closes what is open, one thing a click.
# By default LVGL, crosspad-core and crosspad-gui are the ones of the platform
# checkout this repo is a component of (components/crosspad-sequencer); else
# pass -DLVGL_DIR=<path> -DCROSSPAD_CORE_DIR=<path> -DCROSSPAD_GUI_DIR=<path>.
# LVGL and ArduinoJson are fetched when they are not there.

cmake_minimum_required(VERSION 3.14)
project(crosspad-sequencer-tests C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(LVGL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../managed_components/lvgl__lvgl"
    CACHE PATH "LVGL source tree (the board builds 9.3.0)")
set(ARDUINOJSON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../managed_components/bblanchon__ArduinoJson"
    CACHE PATH "ArduinoJson source tree (crosspad-core's headers include it)")
set(CROSSPAD_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../crosspad-core" CACHE PATH "crosspad-core checkout")
set(CROSSPAD_GUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../crosspad-gui" CACHE PATH "crosspad-gui checkout")

include(FetchContent)
include(CTest)

if(NOT EXISTS "${LVGL_DIR}/src/lv_init.c")
    FetchContent_Declare(
        lvgl
        GIT_REPOSITORY https://github.com/lvgl/lvgl.git
        GIT_TAG        v9.3.0
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  none          # its sources only: built below with tests/lv_conf.h
    )
    FetchContent_MakeAvailable(lvgl)
    set(LVGL_DIR "${lvgl_SOURCE_DIR}" CACHE PATH "LVGL source tree (the board builds 9.3.0)" FORCE)
endif()
if(NOT EXISTS "${ARDUINOJSON_DIR}/src/ArduinoJson.h")
    FetchContent_Declare(
        ArduinoJson
        GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git
        GIT_TAG        v7.4.2
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  none
    )
    FetchContent_MakeAvailable(ArduinoJson)
    set(ARDUINOJSON_DIR "${arduinojson_SOURCE_DIR}" CACHE PATH "ArduinoJson source tree" FORCE)
endif()
foreach(_dir CROSSPAD_CORE_DIR CROSSPAD_GUI_DIR)
    if(NOT EXISTS "${${_dir}}/include")
        message(FATAL_ERROR "${_dir}=${${_dir}} is not a checkout; pass -D${_dir}=<path>")
    endif()
endforeach()

file(GLOB_RECURSE _lvgl_srcs "${LVGL_DIR}/src/*.c")
add_library(seq_test_lvgl STATIC ${_lvgl_srcs})
target_compile_definitions(seq_test_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)
target_include_directories(seq_test_lvgl PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${LVGL_DIR} ${LVGL_DIR}/src)
target_compile_options(seq_test_lvgl PRIVATE -O1 -w)

# crosspad-core's portable sources, as crosspad-gui's own tests build them.
file(GLOB_RECURSE _core_srcs "${CROSSPAD_CORE_DIR}/src/*.cpp")
list(FILTER _core_srcs EXCLUDE REGEX "/Stm32Manager\\.cpp$")
add_library(seq_test_core STATIC ${_core_srcs})
target_include_directories(seq_test_core PUBLIC ${CROSSPAD_CORE_DIR}/include ${ARDUINOJSON_DIR}/src)
target_compile_definitions(seq_test_core PUBLIC USE_LVGL=1)
target_compile_options(seq_test_core PRIVATE -O1 -w)

# crosspad-gui whole, for the test of the whole app; the fonts are LVGL's here.
file(GLOB_RECURSE _gui_srcs "${CROSSPAD_GUI_DIR}/src/*.cpp" "${CROSSPAD_GUI_DIR}/src/*.c")
list(FILTER _gui_srcs EXCLUDE REGEX "/src/fonts/")
add_library(seq_test_gui STATIC ${_gui_srcs})
target_include_directories(seq_test_gui PUBLIC ${CROSSPAD_GUI_DIR}/include)
target_link_libraries(seq_test_gui PUBLIC seq_test_core seq_test_lvgl)
target_compile_options(seq_test_gui PRIVATE -O1 -w)

# One program a test, each with the screen itself and what it uses of crosspad-gui.
function(seq_screen_test name source)
    add_executable(${name}
        ${source}
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/seq_editor.cpp
        ${CROSSPAD_GUI_DIR}/src/design/cp_font_body_8.c
        ${CROSSPAD_GUI_DIR}/src/design/cp_scale.c
        ${CROSSPAD_GUI_DIR}/src/components/nav_group.cpp
        ${CROSSPAD_GUI_DIR}/src/widgets/gui_helpers.cpp
    )
    target_include_directories(${name} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${CMAKE_CURRENT_SOURCE_DIR}/../include
        ${CROSSPAD_GUI_DIR}/include)
    target_compile_options(${name} PRIVATE -Wall -Wextra -O1)
    target_link_libraries(${name} PRIVATE seq_test_core seq_test_lvgl)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

seq_screen_test(seq_grid_cycle_test test_grid_cycle.cpp)
seq_screen_test(seq_hold_test test_hold.cpp)
seq_screen_test(seq_step_grid_test test_step_grid.cpp)

add_executable(seq_back_test
    test_back.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/SequencerApp.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/seq_editor.cpp)
target_include_directories(seq_back_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_compile_options(seq_back_test PRIVATE -Wall -Wextra -O1)
target_link_libraries(seq_back_test PRIVATE seq_test_gui)
add_test(NAME seq_back_test COMMAND seq_back_test)

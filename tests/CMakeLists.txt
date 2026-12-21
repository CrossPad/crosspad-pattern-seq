# Host test for the Sequencer's screen, no board. Build and run:
#   cmake -S tests -B tests/build && cmake --build tests/build && ctest --test-dir tests/build
# seq_hold_test: seq_editor.cpp on LVGL with a buffer for a display, a scripted
# finger and encoder, and crosspad-core's own pattern sequencer and transport:
# what a tap and a hold of the green row's keys do.
# By default LVGL, crosspad-core and crosspad-gui are the ones of the platform
# checkout this repo is a component of (components/crosspad-sequencer); else
# pass -DLVGL_DIR=<path> -DCROSSPAD_CORE_DIR=<path> -DCROSSPAD_GUI_DIR=<path>.
# LVGL alone is fetched when it is not there.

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

add_executable(seq_hold_test
    test_hold.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/seq_editor.cpp
    ${CROSSPAD_GUI_DIR}/src/design/cp_font_body_8.c
    ${CROSSPAD_GUI_DIR}/src/widgets/gui_helpers.cpp
)
target_include_directories(seq_hold_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CROSSPAD_GUI_DIR}/include)
target_compile_options(seq_hold_test PRIVATE -Wall -Wextra -O1)
target_link_libraries(seq_hold_test PRIVATE seq_test_core seq_test_lvgl)
add_test(NAME seq_hold_test COMMAND seq_hold_test)

# seq_step_grid_test: STEP's sixteen keys at each GRID value -- a note on any
# step is selected, framed, nudged and changed in velocity.
add_executable(seq_step_grid_test
    test_step_grid.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/seq_editor.cpp
    ${CROSSPAD_GUI_DIR}/src/design/cp_font_body_8.c
    ${CROSSPAD_GUI_DIR}/src/widgets/gui_helpers.cpp
)
target_include_directories(seq_step_grid_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CROSSPAD_GUI_DIR}/include)
target_compile_options(seq_step_grid_test PRIVATE -Wall -Wextra -O1)
target_link_libraries(seq_step_grid_test PRIVATE seq_test_core seq_test_lvgl)
add_test(NAME seq_step_grid_test COMMAND seq_step_grid_test)

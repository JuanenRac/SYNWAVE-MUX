# =============================================================================
# SYNWAVE - CMakeLists.txt
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
cmake_minimum_required(VERSION 3.22)
project(synwave_mux VERSION 0.0.2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(MSVC)
  add_compile_options(/W4 /WX)
else()
  add_compile_options(-Wall -Wextra -Wpedantic -Werror)
endif()

enable_testing()

function(synwave_test name)
  add_executable(${name} tests/${name}.cpp)
  target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  add_test(NAME ${name} COMMAND ${name})
endfunction()

synwave_test(test_band)
synwave_test(test_mpx_config)
target_compile_definitions(test_mpx_config PRIVATE SYNWAVE_MUX_EXAMPLE_CONF="${CMAKE_CURRENT_SOURCE_DIR}/docs/examples/mux.conf")
synwave_test(test_rds)
synwave_test(test_mpx)
synwave_test(test_edi_limits)
synwave_test(test_fic)
synwave_test(test_edi)
target_compile_definitions(test_edi PRIVATE SYNWAVE_MUX_EXAMPLE_EDI="${CMAKE_CURRENT_SOURCE_DIR}/docs/examples/edi.conf")
synwave_test(test_mpx_limits)
synwave_test(test_mpx_inputs)
synwave_test(test_pft)
synwave_test(test_multiplex)
synwave_test(test_edi_out)
target_compile_definitions(test_edi_out PRIVATE SYNWAVE_MUX_EXAMPLE_EDI_OUT="${CMAKE_CURRENT_SOURCE_DIR}/docs/examples/edi_out.conf")
synwave_test(test_channel_coding)
synwave_test(test_ofdm)
synwave_test(test_multiplex_config)
target_compile_definitions(test_multiplex_config PRIVATE SYNWAVE_MUX_EXAMPLE_MULTIPLEX="${CMAKE_CURRENT_SOURCE_DIR}/docs/examples/multiplex.conf")
if(WIN32)
  target_link_libraries(test_edi_out PRIVATE ws2_32)
endif()

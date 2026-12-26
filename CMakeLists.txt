# =============================================================================
# SYNWAVE - CMakeLists.txt
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
cmake_minimum_required(VERSION 3.22)
project(synwave_mux VERSION 0.1.2 LANGUAGES CXX)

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
synwave_test(test_rds_services)
target_compile_definitions(test_rds_services PRIVATE SYNWAVE_MUX_SERVER_RDS="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/server_rds.conf")
synwave_test(test_mpx)
synwave_test(test_edi_limits)
synwave_test(test_fic)
synwave_test(test_edi)
target_compile_definitions(test_edi PRIVATE SYNWAVE_MUX_EXAMPLE_EDI="${CMAKE_CURRENT_SOURCE_DIR}/docs/examples/edi.conf")
synwave_test(test_mpx_limits)
synwave_test(test_mpx_inputs)
synwave_test(test_pft)
synwave_test(test_multiplex)
synwave_test(test_protection)
synwave_test(test_edi_redundancy)
synwave_test(test_edi_out)
target_compile_definitions(test_edi_out PRIVATE SYNWAVE_MUX_EXAMPLE_EDI_OUT="${CMAKE_CURRENT_SOURCE_DIR}/docs/examples/edi_out.conf")
synwave_test(test_channel_coding)
synwave_test(test_ofdm)
# The model of the modulator against the reference DAB modulator of SYNWAVE, when a checkout of SYNWAVE-RF is named.
set(SYNWAVE_DABMOD_REFERENCE "" CACHE PATH "Checkout of SYNWAVE-RF to compare the modulator model with")
if(SYNWAVE_DABMOD_REFERENCE)
  synwave_test(test_reference_modulator)
  target_include_directories(test_reference_modulator PRIVATE "${SYNWAVE_DABMOD_REFERENCE}/include")
  if(NOT MSVC)
    target_compile_options(test_reference_modulator PRIVATE -O2)
  endif()
endif()
synwave_test(test_multiplex_config)
target_compile_definitions(test_multiplex_config PRIVATE SYNWAVE_MUX_EXAMPLE_MULTIPLEX="${CMAKE_CURRENT_SOURCE_DIR}/docs/examples/multiplex.conf")
if(WIN32)
  target_link_libraries(test_edi_out PRIVATE ws2_32)
endif()

synwave_test(test_net_inputs)
if(WIN32)
  target_link_libraries(test_net_inputs PRIVATE ws2_32)
endif()

# The service (tools/synwave_muxd.cpp) and its tests.
add_executable(synwave-muxd tools/synwave_muxd.cpp)
target_include_directories(synwave-muxd PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
# The modulator of the I/Q file must keep up with real time, so the service is optimised even in a Debug build.
if(NOT MSVC)
  target_compile_options(synwave-muxd PRIVATE -O2)
endif()
synwave_test(test_fig_information)
synwave_test(test_signalling)
target_compile_definitions(test_signalling PRIVATE
                           SYNWAVE_MUX_EXAMPLE_SIGNALLING="${CMAKE_CURRENT_SOURCE_DIR}/docs/examples/multiplex_signalling.conf")
synwave_test(test_time)
synwave_test(test_sfn)
synwave_test(test_service)
target_compile_definitions(test_service PRIVATE SYNWAVE_MUX_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/docs/examples")
synwave_test(test_mux_features)
if(NOT MSVC)
  target_compile_options(test_mux_features PRIVATE -O2)
endif()
synwave_test(test_captures)
target_compile_definitions(test_captures PRIVATE SYNWAVE_CAPTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/captures")
if(WIN32)
  target_link_libraries(test_captures PRIVATE ws2_32)
endif()
synwave_test(test_distribution)
if(NOT MSVC)
  target_compile_options(test_distribution PRIVATE -O2)
endif()
add_test(NAME muxd_example
         COMMAND synwave-muxd --config "${CMAKE_CURRENT_SOURCE_DIR}/docs/examples/muxd.conf" --check)
if(WIN32)
  target_link_libraries(synwave-muxd PRIVATE ws2_32)
  target_link_libraries(test_service PRIVATE ws2_32)
  target_link_libraries(test_mux_features PRIVATE ws2_32)
  target_link_libraries(test_distribution PRIVATE ws2_32)
endif()

# The EDI forwarder (tools/synwave_ediforward.cpp) and its tests.
add_executable(synwave-ediforward tools/synwave_ediforward.cpp)
target_include_directories(synwave-ediforward PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
synwave_test(test_edi_forward)
target_compile_definitions(test_edi_forward PRIVATE SYNWAVE_MUX_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/docs/examples")
add_test(NAME ediforward_example
         COMMAND synwave-ediforward --config "${CMAKE_CURRENT_SOURCE_DIR}/docs/examples/ediforward.conf" --check)
if(WIN32)
  target_link_libraries(synwave-ediforward PRIVATE ws2_32)
  target_link_libraries(test_edi_forward PRIVATE ws2_32)
endif()

# The FM signal engine (tools/synwave_signal_fm.cpp), against a simulated FPGA, and its tests.
find_package(Threads REQUIRED)
add_executable(synwave-signal-fm tools/synwave_signal_fm.cpp)
target_include_directories(synwave-signal-fm PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
# It must be faster than real time, so it is optimised even in a Debug build.
if(NOT MSVC)
  target_compile_options(synwave-signal-fm PRIVATE -O2)
endif()
synwave_test(test_async_resampler)
synwave_test(test_fm_area)
target_link_libraries(test_fm_area PRIVATE Threads::Threads)
synwave_test(test_signal_fm)
target_compile_definitions(test_signal_fm PRIVATE SYNWAVE_MUX_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/docs/examples")
synwave_test(test_signal_inputs)
if(WIN32)
  target_link_libraries(test_signal_inputs PRIVATE ws2_32)
endif()
if(NOT MSVC)
  target_compile_options(test_async_resampler PRIVATE -O2)
  target_compile_options(test_signal_fm PRIVATE -O2)
  target_compile_options(test_signal_inputs PRIVATE -O2)
endif()
add_test(NAME signal_fm_example
         COMMAND synwave-signal-fm --config "${CMAKE_CURRENT_SOURCE_DIR}/docs/examples/signal_fm.conf" --check)

# The loudness leveller of the stations service, a library it loads (tools/station_leveller.py), and its tests.
add_library(synwave-leveller SHARED tools/synwave_leveller.cpp)
target_include_directories(synwave-leveller PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
# It runs for every station, so it is optimised even in a Debug build.
if(NOT MSVC)
  target_compile_options(synwave-leveller PRIVATE -O2)
endif()
synwave_test(test_leveller)
if(NOT MSVC)
  target_compile_options(test_leveller PRIVATE -O2)
endif()

# The chain service (tools/synwave_chain.py), against a stand-in for the programs. The workflow `Chain` runs it for real.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME test_chain COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_chain.py")
  add_test(NAME test_stations COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_stations.py")
  add_test(NAME test_station_leveller
           COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_station_leveller.py"
                   $<TARGET_FILE:synwave-leveller>)
endif()

# The DAB signal engine (tools/synwave_signal_dab.cpp), against a simulated FPGA, and its tests.
add_executable(synwave-signal-dab tools/synwave_signal_dab.cpp)
target_include_directories(synwave-signal-dab PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
if(NOT MSVC)
  target_compile_options(synwave-signal-dab PRIVATE -O2)
endif()
synwave_test(test_signal_dab)
target_compile_definitions(test_signal_dab PRIVATE SYNWAVE_MUX_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/docs/examples")
if(NOT MSVC)
  target_compile_options(test_signal_dab PRIVATE -O2)
endif()
add_test(NAME signal_dab_example
         COMMAND synwave-signal-dab --config "${CMAKE_CURRENT_SOURCE_DIR}/docs/examples/signal_dab.conf" --check)
if(WIN32)
  target_link_libraries(synwave-signal-dab PRIVATE ws2_32)
  target_link_libraries(test_signal_dab PRIVATE ws2_32)
elseif(Python3_Interpreter_FOUND)
  # The multiplexer, a relay that loses datagrams and the engine, over the loopback address.
  add_test(NAME e2e_signal_dab
           COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_signal_dab.py"
                   --muxd $<TARGET_FILE:synwave-muxd> --engine $<TARGET_FILE:synwave-signal-dab>)
  set_tests_properties(e2e_signal_dab PROPERTIES TIMEOUT 120)
endif()

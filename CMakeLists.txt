cmake_minimum_required(VERSION 3.28...3.30)

# Modo "somente testes": logica pura (core/) + testes, sem OBS/Qt/MSVC do template.
# Uso: cmake --preset tests-only && cmake --build --preset tests-only && ctest --preset tests-only
option(BDSM_TESTS_ONLY "Compila apenas core/ e tests/ (sem OBS e sem Qt)" OFF)
if(BDSM_TESTS_ONLY)
  project(bdsm-link-tests LANGUAGES CXX)
  set(CMAKE_CXX_STANDARD 17)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  enable_testing()
  add_subdirectory(core)
  add_subdirectory(tests)
  return()
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" ON)
option(ENABLE_QT "Use Qt functionality" ON)
option(BDSM_BUILD_TESTS "Compila e registra os testes da logica pura (CTest)" ON)

include(compilerconfig)
include(defaults)
include(helpers)

# Logica pura (JSON, LinkState, tally, WebSocket, pareamento, mDNS, armazenamento)
add_subdirectory(core)

if(BDSM_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs)

find_package(obs-frontend-api REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)

# Qt6 pre-compilado do obs-deps (Core, Gui, Widgets, Network...). NAO traz Qt WebSockets:
# o WebSocket e feito em core/ws_codec sobre QTcpSocket.
find_package(Qt6 REQUIRED COMPONENTS Core Widgets Network)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets Qt6::Network)
set_target_properties(${CMAKE_PROJECT_NAME} PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON)

target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE bdsm-core)

target_sources(
  ${CMAKE_PROJECT_NAME}
  PRIVATE
    src/plugin-main.cpp
    src/bdsm_dock.cpp
    src/bdsm_dock.hpp
    src/bsp_browser.cpp
    src/bsp_browser.hpp
    src/bsp_decoder.cpp
    src/bsp_decoder.hpp
    src/bsp_manager.cpp
    src/bsp_manager.hpp
    src/bsp_media_worker.cpp
    src/bsp_media_worker.hpp
    src/bsp_source.cpp
    src/bsp_source.hpp
    src/bsp_stream_session.cpp
    src/bsp_stream_session.hpp
    src/device_manager.cpp
    src/device_manager.hpp
    src/link_connection.cpp
    src/link_connection.hpp
    src/link_types.hpp
    src/mdns_discovery.cpp
    src/mdns_discovery.hpp
    src/obs_bsp_integration.cpp
    src/obs_bsp_integration.hpp
    src/obs_ndi_integration.cpp
    src/obs_ndi_integration.hpp
    src/obs_scene_graph.cpp
    src/obs_scene_graph.hpp
    src/tally_controller.cpp
    src/tally_controller.hpp
)

# FFmpeg do obs-deps (libavcodec/libavutil/libswscale, n8.1.2): decodificacao do BSP (H.264/HEVC/AAC/Opus).
# Os .lib de importacao e os headers estao em <obs-deps>/include e <obs-deps>/lib (o prefixo ja esta em
# CMAKE_PREFIX_PATH, pelo template). As DLLs (avcodec-62.dll, avutil-60.dll, swscale-9.dll) NAO sao empacotadas:
# o OBS ja as traz em bin4bit e o loader as acha la (os_dlopen usa LOAD_LIBRARY_SEARCH_DEFAULT_DIRS, que
# inclui a pasta do obs64.exe). Sem FFmpeg o plugin compila, mas a fonte BSP nao decodifica (avisa no log).
find_path(BDSM_FFMPEG_INCLUDE_DIR libavcodec/avcodec.h PATH_SUFFIXES include)
find_library(BDSM_AVCODEC_LIB NAMES avcodec PATH_SUFFIXES lib)
find_library(BDSM_AVUTIL_LIB NAMES avutil PATH_SUFFIXES lib)
find_library(BDSM_SWSCALE_LIB NAMES swscale PATH_SUFFIXES lib)
if(BDSM_FFMPEG_INCLUDE_DIR AND BDSM_AVCODEC_LIB AND BDSM_AVUTIL_LIB AND BDSM_SWSCALE_LIB)
  message(STATUS "BSP: FFmpeg encontrado: ${BDSM_FFMPEG_INCLUDE_DIR} | ${BDSM_AVCODEC_LIB}")
  target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE "${BDSM_FFMPEG_INCLUDE_DIR}")
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE "${BDSM_AVCODEC_LIB}" "${BDSM_AVUTIL_LIB}" "${BDSM_SWSCALE_LIB}")
  target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE BDSM_HAVE_FFMPEG=1)
  if(MSVC)
    # Delay-load: se o OBS em uso trouxer outra versao do FFmpeg (outro numero major nas DLLs), o plugin e o
    # dock AINDA carregam; so a fonte BSP avisa que nao ha decodificador (bsp_decoder.cpp: ffmpeg_available()).
    # Nomes das DLLs do obs-deps 2026-07-15 (FFmpeg 8.1); manter em sincronia com bsp_decoder.cpp.
    set(BDSM_FFMPEG_DELAYLOAD_DLLS avcodec-62.dll avutil-60.dll swscale-9.dll)
    target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE delayimp)
    foreach(_dll IN LISTS BDSM_FFMPEG_DELAYLOAD_DLLS)
      target_link_options(${CMAKE_PROJECT_NAME} PRIVATE "/DELAYLOAD:${_dll}")
    endforeach()
  endif()
else()
  message(WARNING "BSP: FFmpeg (libavcodec/libavutil/libswscale) NAO encontrado em CMAKE_PREFIX_PATH: a fonte BSP "
                  "sera compilada sem decodificador. Procurado: avcodec.h, avcodec.lib, avutil.lib, swscale.lib")
endif()

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

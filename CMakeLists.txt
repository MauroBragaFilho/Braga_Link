cmake_minimum_required(VERSION 3.16...3.22)

project(bdsm-link-obs VERSION 1.0.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/std:c++17 /Zc:__cplusplus /FI"${CMAKE_CURRENT_SOURCE_DIR}/src/msvc_compat.h")
    add_definitions(-D_SILENCE_STDEXT_ARR_ITERS_DEPRECATION_WARNING)
endif()

# Procurar pelo OBS Studio (necessário ter o SDK ou source code)
find_package(libobs REQUIRED)
find_package(Qt6 COMPONENTS Widgets WebSockets Network REQUIRED)

# Arquivos fonte do plugin
set(PLUGIN_SOURCES
    src/bdsm-link-plugin.cpp
    src/bdsm-link-dock.cpp
    src/bdsm-link-dock.hpp
)

# Criar biblioteca compartilhada do módulo OBS
add_library(bdsm-link-obs MODULE ${PLUGIN_SOURCES})

# Configurar diretórios de include do OBS e Qt
target_link_libraries(bdsm-link-obs
    PRIVATE
        OBS::libobs
        Qt6::Widgets
        Qt6::WebSockets
        Qt6::Network
)

# Habilitar MOC do Qt
set_target_properties(bdsm-link-obs PROPERTIES AUTOMOC ON)

# Configurar opções para Windows/Mac/Linux
if(OS_WINDOWS)
    set_target_properties(bdsm-link-obs PROPERTIES PREFIX "")
endif()

# Instalação do plugin e dependências do Qt6
install(TARGETS bdsm-link-obs
    LIBRARY DESTINATION obs-plugins/64bit
    RUNTIME DESTINATION obs-plugins/64bit
)

if(OS_WINDOWS)
    # Copiar DLLs extras do Qt6 que o OBS padrão não possui
    install(FILES "${Qt6_DIR}/bin/Qt6WebSockets.dll" DESTINATION obs-plugins/64bit)
    install(FILES "${Qt6_DIR}/bin/Qt6Network.dll" DESTINATION obs-plugins/64bit)
endif()

# Configuração do Gerador de Instalador (CPack)
set(CPACK_PACKAGE_NAME "BragaLink-OBS")
set(CPACK_PACKAGE_VENDOR "Braga Digital Studio")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Braga Link - Monitor Plugin for OBS")
set(CPACK_PACKAGE_VERSION "1.0.0")
set(CPACK_GENERATOR "NSIS;ZIP")

# Variáveis do NSIS
set(CPACK_NSIS_DISPLAY_NAME "Braga Link OBS Plugin")
set(CPACK_NSIS_PACKAGE_NAME "Braga Link")

include(CPack)

# Logica pura (so std): sem OBS, sem Qt. Testada por tests/ e ligada ao plugin.
add_library(
  bdsm-core
  STATIC
  bsp_crypto.cpp
  bsp_crypto.hpp
  bsp_crypto_ref.cpp
  bsp_crypto_win.cpp
  bsp_depack.cpp
  bsp_depack.hpp
  bsp_feedback.cpp
  bsp_feedback.hpp
  bsp_jitter.cpp
  bsp_jitter.hpp
  bsp_link.cpp
  bsp_link.hpp
  bsp_pipeline.cpp
  bsp_pipeline.hpp
  bsp_proto.cpp
  bsp_proto.hpp
  bsp_recovery.cpp
  bsp_recovery.hpp
  bsp_rtp.cpp
  bsp_rtp.hpp
  bsp_session.cpp
  bsp_session.hpp
  json.cpp
  json.hpp
  link_state.cpp
  link_state.hpp
  mdns.cpp
  mdns.hpp
  ndi_link.cpp
  ndi_link.hpp
  pairing_proto.cpp
  pairing_proto.hpp
  secret_store.cpp
  secret_store.hpp
  source_naming.cpp
  source_naming.hpp
  tally.cpp
  tally.hpp
  util.cpp
  util.hpp
  ws_codec.cpp
  ws_codec.hpp
)
target_include_directories(bdsm-core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(bdsm-core PUBLIC cxx_std_17)
set_property(TARGET bdsm-core PROPERTY POSITION_INDEPENDENT_CODE ON)
if(WIN32)
  target_link_libraries(bdsm-core PUBLIC crypt32 bcrypt) # DPAPI (CryptProtectData) e CNG (BCrypt*: AES-GCM/HMAC do BSP)
endif()

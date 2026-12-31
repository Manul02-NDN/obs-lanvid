cmake_minimum_required(VERSION 3.24)

project(obs-lanvid
  VERSION 3.1.0
  DESCRIPTION "Cross-platform OBS Studio plugin for the LanVid Video Protocol (v3.1.0)"
  LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(OBS_LANVID_BUILD_PLUGIN   "Build OBS Studio plugin module (obs-lanvid)" ON)
option(OBS_LANVID_BUILD_PREVIEW  "Build standalone Qt6 UI preview app (no OBS runtime required)" ON)
option(OBS_LANVID_ENABLE_SDK     "Link live LanVidSDK v3.1.0 backend" ON)
option(OBS_LANVID_ENABLE_ULLC    "Link ULLC v12.2 Zero-Copy D3D11 GPU receiver on Windows" ON)
option(OBS_LANVID_BUILD_TESTS    "Build live UDP loopback & integration tests" ON)
set(ULLC_CODEC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../ullc-codec" CACHE PATH "Path to ullc-codec repository")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(FindObsSdk)

if(OBS_LANVID_ENABLE_SDK)
  include(FindLanVidSDK)
  if(NOT OBS_LANVID_SDK_FOUND)
    message(WARNING "LanVidSDK not found — falling back to Demo/Mock UI backend. Pass -DLANVID_SDK_DIR=/path/to/LanVidSDK for live protocol mode.")
    set(OBS_LANVID_ENABLE_SDK OFF)
  endif()
endif()

# ---- Core + Qt6 UI library (shared cleanly between OBS plugin, preview, and tests) ----
set(LANVID_UI_CORE_SOURCES
  src/core/color_match_bridge.hpp
  src/core/color_match_bridge.cpp
  src/core/lanvid_backend.hpp
  src/core/lanvid_i18n.hpp
  src/core/lanvid_i18n.cpp
  src/core/lanvid_config.hpp
  src/core/lanvid_config.cpp
  src/core/lan_advertiser.hpp
  src/core/lan_advertiser.cpp
  src/core/intercom_audio_io.hpp
  src/core/intercom_audio_io.cpp
  src/core/studio_shm_audio_reader.hpp
  src/core/studio_shm_audio_reader.cpp
  src/core/mock_backend.hpp
  src/core/mock_backend.cpp
  src/ui/theme/lanvid_theme.hpp
  src/ui/theme/lanvid_theme.cpp
  src/ui/theme/qr_widget.hpp
  src/ui/theme/qr_widget.cpp
  src/ui/theme/vu_meter_widget.hpp
  src/ui/theme/vu_meter_widget.cpp
  src/ui/theme/sparkline_widget.hpp
  src/ui/theme/sparkline_widget.cpp
  src/ui/pages/dashboard_network_page.hpp
  src/ui/pages/dashboard_network_page.cpp
  src/ui/pages/multicam_page.hpp
  src/ui/pages/multicam_page.cpp
  src/ui/pages/camera_control_page.hpp
  src/ui/pages/camera_control_page.cpp
  src/ui/pages/sender_output_page.hpp
  src/ui/pages/sender_output_page.cpp
  src/ui/pages/tally_intercom_page.hpp
  src/ui/pages/tally_intercom_page.cpp
  src/ui/pages/iso_videobus_page.hpp
  src/ui/pages/iso_videobus_page.cpp
  src/ui/pages/telemetry_system_page.hpp
  src/ui/pages/telemetry_system_page.cpp
  src/ui/dock/live_dock_widget.hpp
  src/ui/dock/live_dock_widget.cpp
  src/ui/control_center_dialog.hpp
  src/ui/control_center_dialog.cpp
)

if(OBS_LANVID_ENABLE_SDK AND OBS_LANVID_SDK_FOUND)
  list(APPEND LANVID_UI_CORE_SOURCES
    src/core/sdk_backend.hpp
    src/core/sdk_backend.cpp
  )
endif()

add_library(lanvid_obs_ui STATIC ${LANVID_UI_CORE_SOURCES})
set_target_properties(lanvid_obs_ui PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(lanvid_obs_ui
  PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/audio_bus"
)
target_link_libraries(lanvid_obs_ui
  PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
)
target_compile_definitions(lanvid_obs_ui
  PUBLIC
    OBS_LANVID_VERSION="${PROJECT_VERSION}"
)

if(APPLE)
  target_link_libraries(lanvid_obs_ui PUBLIC
    "-framework CoreAudio"
    "-framework AudioToolbox"
    "-framework CoreFoundation"
  )
elseif(WIN32)
  target_link_libraries(lanvid_obs_ui PUBLIC ws2_32 ole32 advapi32 avrt mmdevapi uuid winmm)
elseif(UNIX)
  target_link_libraries(lanvid_obs_ui PUBLIC ${CMAKE_DL_LIBS})
endif()

if(MSVC)
  target_compile_options(lanvid_obs_ui PRIVATE /W4 /utf-8 /permissive- /wd4324)
else()
  target_compile_options(lanvid_obs_ui PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

if(OBS_LANVID_ENABLE_SDK AND OBS_LANVID_SDK_FOUND)
  target_link_libraries(lanvid_obs_ui PUBLIC ${OBS_LANVID_SDK_TARGET} ${OBS_LANVID_SDK_EXTRA_LIBS})
  target_compile_definitions(lanvid_obs_ui PUBLIC OBS_LANVID_HAS_SDK=1)
endif()

if(EXISTS "${ULLC_CODEC_DIR}/libullc/include/ullc/color_match_solver.hpp")
  target_include_directories(lanvid_obs_ui PUBLIC "${ULLC_CODEC_DIR}/libullc/include")
  target_compile_definitions(lanvid_obs_ui PUBLIC OBS_LANVID_HAS_COLOR_MATCH=1)
  message(STATUS "obs-lanvid: enabled Studio Auto Camera Match coordinator & perceptual Oklab grader")
endif()

# ---- Sovereign MIT ChronoFX (.cfx) Native Host Library (zero Qt dependency, rt_alloc == 0) ----
add_library(obs_cfx_host_lib STATIC
  src/cfx_obs/obs_cfx_host.hpp
  src/cfx_obs/obs_cfx_host.cpp
)
set_target_properties(obs_cfx_host_lib PROPERTIES POSITION_INDEPENDENT_CODE ON AUTOMOC OFF)
target_include_directories(obs_cfx_host_lib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(WIN32)
  target_link_libraries(obs_cfx_host_lib PUBLIC gdi32 dwmapi comdlg32 user32 shell32 ole32)
endif()
if(MSVC)
  target_compile_options(obs_cfx_host_lib PRIVATE /W4 /WX /utf-8 /permissive- /wd4324)
else()
  target_compile_options(obs_cfx_host_lib PRIVATE -Wall -Wextra -Werror)
endif()

target_link_libraries(lanvid_obs_ui PUBLIC obs_cfx_host_lib)

# ---- OBS Studio Plugin Module ----
if(OBS_LANVID_BUILD_PLUGIN)
  if(NOT TARGET OBS::libobs OR NOT TARGET OBS::obs-frontend-api)
    message(FATAL_ERROR
      "OBS Studio headers/libraries not found. Provide libobs + obs-frontend-api via CMAKE_PREFIX_PATH, "
      "or on macOS ensure /Applications/OBS.app and .deps/obs-studio-src exist.")
  endif()

  set(LANVID_OBS_PLUGIN_SOURCES
    src/plugin-main.cpp
    src/obs/lanvid_source.hpp
    src/obs/lanvid_source.cpp
    src/obs/lanvid_studio_audio_source.hpp
    src/obs/lanvid_studio_audio_source.cpp
    src/obs/lanvid_ullc_source.hpp
    src/obs/lanvid_ullc_source.cpp
    src/obs/lanvid_output.hpp
    src/obs/lanvid_output.cpp
    src/obs/lanvid_filter.hpp
    src/obs/lanvid_filter.cpp
    src/cfx_obs/obs_cfx_filter.hpp
    src/cfx_obs/obs_cfx_filter.cpp
    src/obs/obs_tally_bridge.hpp
    src/obs/obs_tally_bridge.cpp
  )

  add_library(obs-lanvid MODULE ${LANVID_OBS_PLUGIN_SOURCES})
  target_link_libraries(obs-lanvid
    PRIVATE
      lanvid_obs_ui
      obs_cfx_host_lib
      OBS::libobs
      OBS::obs-frontend-api
  )

  if(WIN32 AND OBS_LANVID_ENABLE_ULLC)
    if(NOT TARGET ullc_d3d11_receiver AND EXISTS "${ULLC_CODEC_DIR}/CMakeLists.txt")
      set(ULLC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
      set(ULLC_BUILD_BENCH OFF CACHE BOOL "" FORCE)
      set(ULLC_BUILD_GPU_BENCH OFF CACHE BOOL "" FORCE)
      add_subdirectory("${ULLC_CODEC_DIR}" "${CMAKE_BINARY_DIR}/_ullc_codec" EXCLUDE_FROM_ALL)
    endif()
    if(TARGET ullc_d3d11_receiver)
      target_link_libraries(obs-lanvid PRIVATE ullc_d3d11_receiver)
      target_compile_definitions(obs-lanvid PRIVATE OBS_LANVID_HAS_ULLC_D3D11=1)
      message(STATUS "obs-lanvid: enabled ULLC v12.2 Zero-Copy D3D11 GPU source (ullc_d3d11_receiver)")
    endif()
  endif()

  if(MSVC)
    target_compile_options(obs-lanvid PRIVATE /W4 /utf-8 /permissive- /wd4324)
  else()
    target_compile_options(obs-lanvid PRIVATE -Wall -Wextra -Wno-unused-parameter)
  endif()

  if(APPLE)
    set(MACOSX_BUNDLE_EXECUTABLE_NAME "obs-lanvid")
    set(MACOSX_BUNDLE_GUI_IDENTIFIER "com.lanvid.obs-lanvid")
    set(MACOSX_BUNDLE_BUNDLE_NAME "obs-lanvid")
    set(MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
    set(MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}")

    set_target_properties(obs-lanvid PROPERTIES
      BUNDLE TRUE
      BUNDLE_EXTENSION "plugin"
      PREFIX ""
      MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/cmake/Info.plist.in"
      XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "com.lanvid.obs-lanvid"
      BUILD_RPATH "@executable_path/../Frameworks;@loader_path/../Frameworks"
      INSTALL_RPATH "@executable_path/../Frameworks;@loader_path/../Frameworks"
    )

    # Copy locale files into obs-lanvid.plugin/Contents/Resources/locale/
    add_custom_command(TARGET obs-lanvid POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:obs-lanvid>/Contents/Resources/locale"
      COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/data/locale"
        "$<TARGET_BUNDLE_DIR:obs-lanvid>/Contents/Resources/locale"
      COMMENT "Bundling OBS locale files into obs-lanvid.plugin"
    )

    # Rewrite Qt/libobs install names to @rpath and ad-hoc codesign bundle for OBS.app
    add_custom_command(TARGET obs-lanvid POST_BUILD
      COMMAND /bin/sh "${CMAKE_CURRENT_SOURCE_DIR}/cmake/macos_fixup_plugin.sh"
        "$<TARGET_FILE:obs-lanvid>" "$<TARGET_BUNDLE_DIR:obs-lanvid>"
      COMMENT "Normalizing @rpath Qt framework references and signing obs-lanvid.plugin"
    )

    # Install directly into user OBS Studio plugins directory
    add_custom_target(install-obs-macos
      DEPENDS obs-lanvid
      COMMAND ${CMAKE_COMMAND} -E make_directory "$ENV{HOME}/Library/Application Support/obs-studio/plugins"
      COMMAND ${CMAKE_COMMAND} -E rm -rf "$ENV{HOME}/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin"
      COMMAND ${CMAKE_COMMAND} -E copy_directory
        "$<TARGET_BUNDLE_DIR:obs-lanvid>"
        "$ENV{HOME}/Library/Application Support/obs-studio/plugins/obs-lanvid.plugin"
      COMMENT "Installing obs-lanvid.plugin into ~/Library/Application Support/obs-studio/plugins/"
    )
  elseif(WIN32)
    set_target_properties(obs-lanvid PROPERTIES PREFIX "")
    install(TARGETS obs-lanvid
      LIBRARY DESTINATION "obs-plugins/64bit"
      RUNTIME DESTINATION "obs-plugins/64bit"
    )
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/data/"
      DESTINATION "data/obs-plugins/obs-lanvid"
    )
  else()
    set_target_properties(obs-lanvid PROPERTIES PREFIX "")
    include(GNUInstallDirs)
    install(TARGETS obs-lanvid
      LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/obs-plugins"
    )
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/data/"
      DESTINATION "${CMAKE_INSTALL_DATADIR}/obs/obs-plugins/obs-lanvid"
    )
  endif()
endif()

# ---- Standalone Qt6 UI Preview (supports --live for real LanVidSDK and --demo for mock UI) ----
if(OBS_LANVID_BUILD_PREVIEW)
  add_executable(lanvid_obs_ui_preview tools/ui_preview_main.cpp)
  if(WIN32)
    target_sources(lanvid_obs_ui_preview PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tools/resources/lanvid_control_center.rc)
  endif()
  target_link_libraries(lanvid_obs_ui_preview PRIVATE lanvid_obs_ui)
  if(WIN32)
    set_target_properties(lanvid_obs_ui_preview PROPERTIES WIN32_EXECUTABLE ON)
    if(MSVC)
      target_link_options(lanvid_obs_ui_preview PRIVATE /ENTRY:mainCRTStartup)
    elseif(MINGW)
      target_link_options(lanvid_obs_ui_preview PRIVATE -mwindows)
    endif()
  endif()
  if(APPLE)
    set(_preview_rpaths "")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.deps/qt6/lib")
      list(APPEND _preview_rpaths "${CMAKE_CURRENT_SOURCE_DIR}/.deps/qt6/lib")
    endif()
    if(EXISTS "${OBS_APP_PATH}/Contents/Frameworks")
      list(APPEND _preview_rpaths "${OBS_APP_PATH}/Contents/Frameworks")
    endif()
    set_target_properties(lanvid_obs_ui_preview PROPERTIES
      BUILD_RPATH "${_preview_rpaths}"
    )
  endif()
endif()

# ---- End-to-End UDP Loopback & Studio SHM Audio Bus Tests ----
if(OBS_LANVID_BUILD_TESTS)
  enable_testing()
  add_executable(test_obs_shm_audio_bus tests/test_obs_shm_audio_bus.cpp)
  target_link_libraries(test_obs_shm_audio_bus PRIVATE lanvid_obs_ui)
  if(MSVC)
    target_compile_options(test_obs_shm_audio_bus PRIVATE /W4 /utf-8 /permissive- /wd4324)
  endif()
  add_test(NAME test_obs_shm_audio_bus COMMAND test_obs_shm_audio_bus)

  add_executable(test_obs_cfx_filter_host tests/test_obs_cfx_filter_host.cpp)
  set_target_properties(test_obs_cfx_filter_host PROPERTIES AUTOMOC OFF)
  target_link_libraries(test_obs_cfx_filter_host PRIVATE obs_cfx_host_lib)
  if(MSVC)
    target_compile_options(test_obs_cfx_filter_host PRIVATE /W4 /WX /utf-8 /permissive- /wd4324)
  else()
    target_compile_options(test_obs_cfx_filter_host PRIVATE -Wall -Wextra -Werror)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
      target_compile_options(test_obs_cfx_filter_host PRIVATE -Wno-mismatched-new-delete)
    endif()
  endif()
  add_test(NAME test_obs_cfx_filter_host COMMAND test_obs_cfx_filter_host)

  add_executable(test_arch03_av_lipsync_and_fp16_bridge tests/test_arch03_av_lipsync_and_fp16_bridge.cpp)
  set_target_properties(test_arch03_av_lipsync_and_fp16_bridge PROPERTIES AUTOMOC OFF)
  target_include_directories(test_arch03_av_lipsync_and_fp16_bridge PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_compile_definitions(test_arch03_av_lipsync_and_fp16_bridge PRIVATE
    OBS_LANVID_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  )
  if(MSVC)
    target_compile_options(test_arch03_av_lipsync_and_fp16_bridge PRIVATE /W4 /WX /utf-8 /permissive- /wd4324)
  else()
    target_compile_options(test_arch03_av_lipsync_and_fp16_bridge PRIVATE -Wall -Wextra -Werror)
  endif()
  add_test(NAME test_arch03_av_lipsync_and_fp16_bridge COMMAND test_arch03_av_lipsync_and_fp16_bridge)

  if(OBS_LANVID_ENABLE_SDK AND OBS_LANVID_SDK_FOUND)
    add_executable(test_obs_lanvid_loopback tests/test_obs_lanvid_loopback.cpp)
    target_link_libraries(test_obs_lanvid_loopback PRIVATE lanvid_obs_ui)
    if(APPLE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.deps/qt6/lib")
      set_target_properties(test_obs_lanvid_loopback PROPERTIES
        BUILD_RPATH "${CMAKE_CURRENT_SOURCE_DIR}/.deps/qt6/lib"
      )
    endif()
    add_test(NAME test_obs_lanvid_loopback COMMAND test_obs_lanvid_loopback)
    if(WIN32)
      set_tests_properties(test_obs_lanvid_loopback PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:C:/dev/LanVid/sdk-win64/bin;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        TIMEOUT 30
      )
    endif()
  endif()
endif()

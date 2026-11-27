# Finder for LanVid Video SDK v3.0.0 across macOS, Windows, and Linux.
# Prefers static LanVidSDK::VideoStatic (+ libopus.a) so obs-lanvid is a single self-contained
# OBS plugin binary without external runtime dylib/DLL lookup issues.

set(LANVID_SDK_DIR "" CACHE PATH "Optional root prefix of LanVidSDK installation")

set(_LV_HINTS)
if(LANVID_SDK_DIR)
  list(APPEND _LV_HINTS "${LANVID_SDK_DIR}")
endif()
if(DEFINED ENV{LANVID_SDK_DIR} AND NOT "$ENV{LANVID_SDK_DIR}" STREQUAL "")
  list(APPEND _LV_HINTS "$ENV{LANVID_SDK_DIR}")
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.deps/lanvid-sdk")
  list(APPEND _LV_HINTS "${CMAKE_CURRENT_SOURCE_DIR}/.deps/lanvid-sdk")
endif()

if(APPLE)
  list(APPEND _LV_HINTS
    "$ENV{HOME}/LanVid/lanvid/dist/LanVidSDK-v3.1.0"
    "$ENV{HOME}/LanVid/lanvid/dist/LanVidCrossLinkSDK-v3.1.0"
    "$ENV{HOME}/LanVid/lanvid/dist/LanVidSDK-v3.0.0"
    "$ENV{HOME}/LanVid/lanvid/dist/LanVidCrossLinkSDK-v3.0.0"
    "/usr/local/LanVidSDK"
    "/usr/local"
  )
elseif(WIN32)
  list(APPEND _LV_HINTS
    "$ENV{USERPROFILE}/LanVid/lanvid/dist/LanVidSDK-v3.1.0"
    "$ENV{USERPROFILE}/LanVid/lanvid/dist/LanVidSDK-v3.0.0"
    "C:/Program Files/LanVidSDK"
    "C:/LanVidSDK"
  )
else()
  list(APPEND _LV_HINTS
    "$ENV{HOME}/LanVid/lanvid/dist/LanVidSDK-v3.1.0"
    "$ENV{HOME}/LanVid/lanvid/dist/LanVidSDK-v3.0.0"
    "/usr/local/LanVidSDK"
    "/usr/local"
    "/opt/LanVidSDK"
  )
endif()

find_package(LanVidSDK QUIET CONFIG
  HINTS ${_LV_HINTS}
  PATH_SUFFIXES "" lib/cmake/LanVidSDK lib64/cmake/LanVidSDK
)

set(OBS_LANVID_SDK_FOUND FALSE)
set(OBS_LANVID_SDK_TARGET "")
set(OBS_LANVID_SDK_EXTRA_LIBS "")

if(TARGET LanVidSDK::VideoStatic)
  set(OBS_LANVID_SDK_TARGET LanVidSDK::VideoStatic)
  set(OBS_LANVID_SDK_FOUND TRUE)
  # Locate companion static libopus installed beside liblanvid_core.a
  get_target_property(_lv_static_loc LanVidSDK::VideoStatic IMPORTED_LOCATION_RELEASE)
  if(NOT _lv_static_loc)
    get_target_property(_lv_static_loc LanVidSDK::VideoStatic IMPORTED_LOCATION)
  endif()
  if(_lv_static_loc)
    get_filename_component(_lv_lib_dir "${_lv_static_loc}" DIRECTORY)
    find_library(_LV_OPUS_LIB NAMES opus libopus HINTS "${_lv_lib_dir}" NO_DEFAULT_PATH)
    if(NOT _LV_OPUS_LIB)
      find_library(_LV_OPUS_LIB NAMES opus)
    endif()
    if(_LV_OPUS_LIB)
      list(APPEND OBS_LANVID_SDK_EXTRA_LIBS "${_LV_OPUS_LIB}")
    endif()
  endif()
elseif(TARGET LanVidSDK::Video)
  set(OBS_LANVID_SDK_TARGET LanVidSDK::Video)
  set(OBS_LANVID_SDK_FOUND TRUE)
elseif(TARGET LanVidSDK::Core)
  set(OBS_LANVID_SDK_TARGET LanVidSDK::Core)
  set(OBS_LANVID_SDK_FOUND TRUE)
endif()

if(OBS_LANVID_SDK_FOUND)
  message(STATUS "obs-lanvid: using LanVidSDK target '${OBS_LANVID_SDK_TARGET}' (extra: '${OBS_LANVID_SDK_EXTRA_LIBS}')")
endif()

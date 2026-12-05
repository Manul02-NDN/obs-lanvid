# Cross-platform OBS Studio (libobs + obs-frontend-api) and Qt6 discovery.
# 1. Prefers standard find_package(libobs CONFIG) + find_package(obs-frontend-api CONFIG)
#    (Linux system packages, obs-plugintemplate CI on Windows/macOS/Linux).
# 2. On macOS local development, automatically falls back to headers in .deps/obs-studio-src
#    linked against /Applications/OBS.app/Contents/Frameworks/{libobs.framework,obs-frontend-api.dylib}.

set(OBS_APP_PATH "/Applications/OBS.app" CACHE PATH "Path to OBS.app on macOS for local plugin builds")
set(OBS_STUDIO_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.deps/obs-studio-src" CACHE PATH "Path to OBS Studio source headers")
set(OBS_WIN_LIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.deps/obs-win-libs" CACHE PATH "Path to generated Windows libobs/obs-frontend-api .lib files")
set(OBS_SDK_DIR "" CACHE PATH "Path to flattened Windows OBS SDK directory containing include/ and lib/")

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.deps/qt6")
  list(PREPEND CMAKE_PREFIX_PATH "${CMAKE_CURRENT_SOURCE_DIR}/.deps/qt6")
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets)

# macOS 26+/27+ SDK removed the deprecated Carbon AGL framework still referenced by Qt 6.8 WrapOpenGL.
if(APPLE AND TARGET WrapOpenGL::WrapOpenGL)
  get_target_property(_wgl_libs WrapOpenGL::WrapOpenGL INTERFACE_LINK_LIBRARIES)
  if(_wgl_libs)
    list(FILTER _wgl_libs EXCLUDE REGEX "(^|/)AGL(\\.framework)?$|^-framework AGL$")
    set_target_properties(WrapOpenGL::WrapOpenGL PROPERTIES INTERFACE_LINK_LIBRARIES "${_wgl_libs}")
  endif()
endif()

find_package(libobs QUIET)
find_package(obs-frontend-api QUIET)

if(NOT TARGET OBS::libobs)
  if(APPLE AND EXISTS "${OBS_APP_PATH}/Contents/Frameworks/libobs.framework/Versions/A/libobs"
     AND EXISTS "${OBS_STUDIO_SRC_DIR}/libobs/obs-module.h")
    set(_obs_gen_inc "${CMAKE_BINARY_DIR}/generated/obs-headers")
    file(MAKE_DIRECTORY "${_obs_gen_inc}")
    set(OBS_DATA_PATH "")
    set(OBS_PLUGIN_PATH "")
    set(OBS_PLUGIN_DESTINATION "")
    set(OBS_RELEASE_CANDIDATE 0)
    set(OBS_BETA 0)
    configure_file(
      "${OBS_STUDIO_SRC_DIR}/libobs/obsconfig.h.in"
      "${_obs_gen_inc}/obsconfig.h"
      @ONLY
    )

    add_library(OBS::libobs SHARED IMPORTED)
    set_target_properties(OBS::libobs PROPERTIES
      IMPORTED_LOCATION "${OBS_APP_PATH}/Contents/Frameworks/libobs.framework/Versions/A/libobs"
      INTERFACE_INCLUDE_DIRECTORIES "${OBS_STUDIO_SRC_DIR}/libobs;${_obs_gen_inc}"
    )

    add_library(OBS::obs-frontend-api SHARED IMPORTED)
    set_target_properties(OBS::obs-frontend-api PROPERTIES
      IMPORTED_LOCATION "${OBS_APP_PATH}/Contents/Frameworks/obs-frontend-api.dylib"
      INTERFACE_INCLUDE_DIRECTORIES "${OBS_STUDIO_SRC_DIR}/frontend/api;${OBS_STUDIO_SRC_DIR}/libobs;${_obs_gen_inc}"
    )

    message(STATUS "obs-lanvid: using local OBS.app frameworks (${OBS_APP_PATH}) + headers (${OBS_STUDIO_SRC_DIR})")
  elseif(WIN32 AND OBS_SDK_DIR
         AND EXISTS "${OBS_SDK_DIR}/include/obs-module.h"
         AND EXISTS "${OBS_SDK_DIR}/lib/obs.lib"
         AND EXISTS "${OBS_SDK_DIR}/lib/obs-frontend-api.lib")
    add_library(OBS::libobs UNKNOWN IMPORTED)
    set_target_properties(OBS::libobs PROPERTIES
      IMPORTED_LOCATION "${OBS_SDK_DIR}/lib/obs.lib"
      INTERFACE_INCLUDE_DIRECTORIES "${OBS_SDK_DIR}/include"
    )

    add_library(OBS::obs-frontend-api UNKNOWN IMPORTED)
    set_target_properties(OBS::obs-frontend-api PROPERTIES
      IMPORTED_LOCATION "${OBS_SDK_DIR}/lib/obs-frontend-api.lib"
      INTERFACE_INCLUDE_DIRECTORIES "${OBS_SDK_DIR}/include"
    )

    message(STATUS "obs-lanvid: using Windows OBS SDK (${OBS_SDK_DIR})")
  elseif(WIN32 AND EXISTS "${OBS_WIN_LIB_DIR}/obs.lib"
         AND EXISTS "${OBS_WIN_LIB_DIR}/obs-frontend-api.lib"
         AND EXISTS "${OBS_STUDIO_SRC_DIR}/libobs/obs-module.h")
    set(_obs_gen_inc "${CMAKE_BINARY_DIR}/generated/obs-headers")
    file(MAKE_DIRECTORY "${_obs_gen_inc}")
    set(OBS_DATA_PATH "")
    set(OBS_PLUGIN_PATH "")
    set(OBS_PLUGIN_DESTINATION "")
    set(OBS_RELEASE_CANDIDATE 0)
    set(OBS_BETA 0)
    configure_file(
      "${OBS_STUDIO_SRC_DIR}/libobs/obsconfig.h.in"
      "${_obs_gen_inc}/obsconfig.h"
      @ONLY
    )

    add_library(OBS::libobs UNKNOWN IMPORTED)
    set_target_properties(OBS::libobs PROPERTIES
      IMPORTED_LOCATION "${OBS_WIN_LIB_DIR}/obs.lib"
      INTERFACE_INCLUDE_DIRECTORIES "${OBS_STUDIO_SRC_DIR}/libobs;${_obs_gen_inc}"
    )

    add_library(OBS::obs-frontend-api UNKNOWN IMPORTED)
    set_target_properties(OBS::obs-frontend-api PROPERTIES
      IMPORTED_LOCATION "${OBS_WIN_LIB_DIR}/obs-frontend-api.lib"
      INTERFACE_INCLUDE_DIRECTORIES "${OBS_STUDIO_SRC_DIR}/frontend/api;${OBS_STUDIO_SRC_DIR}/libobs;${_obs_gen_inc}"
    )

    message(STATUS "obs-lanvid: using Windows OBS import libs (${OBS_WIN_LIB_DIR}) + headers (${OBS_STUDIO_SRC_DIR})")
  else()
    # Linux system libobs fallback (pkg-config or /usr/include/obs)
    find_path(_OBS_INC_DIR NAMES obs-module.h PATH_SUFFIXES obs)
    find_library(_OBS_LIB NAMES obs libobs)
    find_path(_OBS_FE_INC_DIR NAMES obs-frontend-api.h PATH_SUFFIXES obs)
    find_library(_OBS_FE_LIB NAMES obs-frontend-api)
    if(_OBS_INC_DIR AND _OBS_LIB AND _OBS_FE_INC_DIR AND _OBS_FE_LIB)
      add_library(OBS::libobs UNKNOWN IMPORTED)
      set_target_properties(OBS::libobs PROPERTIES
        IMPORTED_LOCATION "${_OBS_LIB}"
        INTERFACE_INCLUDE_DIRECTORIES "${_OBS_INC_DIR}"
      )
      add_library(OBS::obs-frontend-api UNKNOWN IMPORTED)
      set_target_properties(OBS::obs-frontend-api PROPERTIES
        IMPORTED_LOCATION "${_OBS_FE_LIB}"
        INTERFACE_INCLUDE_DIRECTORIES "${_OBS_FE_INC_DIR}"
      )
      message(STATUS "obs-lanvid: using system libobs (${_OBS_LIB})")
    endif()
  endif()
endif()

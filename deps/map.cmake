# Map -- Metaversal Corp C++ library. Mirrors RMAP's integration pattern.
#
# Static from Sneeze's perspective (BUILD_SHARED_LIBS OFF -> Map.lib). Installs
# a find_package(Map CONFIG) package exporting target Map::Map, consumed by
# src/CMakeLists.txt.
#
# Dependency policy: FULL SHARING. Rather than let Map git-fetch and rebuild its
# own RMAP + json/asio/websocketpp/boringssl/curl/socketio (which would even
# duplicate a whole nested RMAP-with-its-own-deps under Map/build/rmap/), we
# point every Map_USE_SYSTEM_* at the copies Sneeze already builds:
#   - RMAP                        -> find_package(RMAP CONFIG) via CMAKE_PREFIX_PATH
#                                    (Sneeze's rmap dep installs to LIBS_DIR/RMAP/install).
#   - Eclips3                     -> find_package(Eclips3 CONFIG) via CMAKE_PREFIX_PATH
#                                    (LIBS_DIR/Eclips3/install).
#   - json / asio / websocketpp   -> find_package(... CONFIG) via CMAKE_PREFIX_PATH
#        (asio + websocketpp ship no upstream config; deps/asio.cmake and
#         deps/websocketpp.cmake synthesize minimal ones into their installs).
#   - boringssl / curl / socketio -> Map's *_USE_SYSTEM_* has no find_package
#        path for these compiled deps, so Map's CMakeLists reads Map_SYSTEM_*_ROOT
#        install trees instead.
#
# CRITICAL CASING NOTE: Map's CMakeLists.txt declares its options with the
# project name "Map" as written by project(Map ...) -- so they are
# Map_USE_SYSTEM_*, not MAP_USE_SYSTEM_*. CMake variables ARE case-sensitive,
# and passing -DMAP_USE_SYSTEM_JSON=ON (all caps) leaves Map_USE_SYSTEM_JSON at
# its OFF default and Map silently git-fetches and rebuilds its own copy. RMAP
# happens to be immune because its project name is already all caps
# (project(RMAP ...) -> RMAP_USE_SYSTEM_*). Every -DMap_* below must match Map's
# option casing exactly, or the sharing does not happen.
#
# Map.h exposes nlohmann::ordered_json across its public ABI, so Map and Sneeze
# must stay pinned to the same nlohmann_json (3.11.3). Keep them in step on bumps.

set (_repo "${SNEEZE_DEP_REPO}/${DEP_FOLDER_map}")
if (EXISTS "${_repo}/.git")
   set (_git_args)
else ()
   set (_git_args
      GIT_REPOSITORY ${DEP_URL_map}
      GIT_TAG        ${DEP_REF_map}        # no release tag cut yet; pin one when available
      GIT_SHALLOW    ON
   )
endif ()

# Install trees of Sneeze's copies of Map's dependencies.
set (_rmap_root    "${LIBS_DIR}/RMAP/install")
set (_eclips3_root "${LIBS_DIR}/Eclips3/install")
set (_json_root    "${LIBS_DIR}/nlohmann-json/install")
set (_asio_root    "${LIBS_DIR}/asio/install")
set (_wspp_root    "${LIBS_DIR}/websocketpp/install")

# find_package(RMAP/Eclips3/json/asio/websocketpp CONFIG) search roots. Joined
# with '|' so the multi-entry path survives ExternalProject arg splitting
# (LIST_SEPARATOR below).
set (_map_prefix_path "${_rmap_root}|${_eclips3_root}|${_json_root}|${_asio_root}|${_wspp_root}")

# Cross toolchains (iOS/Android) restrict find_package to the sysroot.
set (_map_find_args)
if (ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "iOS")
   set (_map_find_args -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=BOTH)
endif ()

ExternalProject_Add (map
   ${_git_args}
   SOURCE_DIR       "${_repo}"
   BINARY_DIR       "${LIBS_DIR}/Map/build"
   INSTALL_DIR      "${LIBS_DIR}/Map/install"
   LIST_SEPARATOR   |
   CMAKE_ARGS
      -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>
      -DCMAKE_BUILD_TYPE=${SNEEZE_CONFIG}
      -DBUILD_SHARED_LIBS=OFF
      -DCMAKE_PREFIX_PATH=${_map_prefix_path}
      -DMap_USE_SYSTEM_RMAP=ON
      -DMap_USE_SYSTEM_ECLIPS3=ON
      -DMap_USE_SYSTEM_JSON=ON
      -DMap_USE_SYSTEM_ASIO=ON
      -DMap_USE_SYSTEM_WEBSOCKETPP=ON
      -DMap_USE_SYSTEM_BORINGSSL=ON
      -DMap_USE_SYSTEM_CURL=ON
      -DMap_USE_SYSTEM_SIOCLIENT=ON
      -DMap_SYSTEM_BORINGSSL_ROOT=${LIBS_DIR}/boringssl/install
      -DMap_SYSTEM_CURL_ROOT=${LIBS_DIR}/curl/install
      -DMap_SYSTEM_SIOCLIENT_ROOT=${LIBS_DIR}/socketio/install
      ${_map_find_args}
      ${CROSS_COMPILE_ARGS}
   CMAKE_CACHE_ARGS
      ${CROSS_COMPILE_CACHE_ARGS}
   BUILD_BYPRODUCTS
      "${LIBS_DIR}/Map/install/lib/${CMAKE_STATIC_LIBRARY_PREFIX}Map${CMAKE_STATIC_LIBRARY_SUFFIX}"
)

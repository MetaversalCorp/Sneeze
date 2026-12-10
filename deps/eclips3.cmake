# Eclips3 -- geometry and time library (Metaversal Corp).
#
# Points, vectors, quaternions, matrices, coordinates, and shapes (sphere,
# ellipsoid, box, ray, plane, line) in double and float, plus the time
# scales (UTC, TT ticks since J2000.0, 1601 ticks, civil, ISO-8601). Its
# install tree ships an Eclips3Config.cmake, so Sneeze calls
# find_package(Eclips3 CONFIG) and links Eclips3::Eclips3; no find module.

set (ECLIPS3_EXTRA_ARGS)
if (WIN32)
   list (APPEND ECLIPS3_EXTRA_ARGS
      -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>DLL
      -DCMAKE_POLICY_DEFAULT_CMP0091=NEW)
endif ()

set (_repo "${SNEEZE_DEP_REPO}/${DEP_FOLDER_eclips3}")
if (EXISTS "${_repo}/.git")
   set (_git_args)
else ()
   set (_git_args
      GIT_REPOSITORY ${DEP_URL_eclips3}
      GIT_TAG        ${DEP_REF_eclips3}
      GIT_SHALLOW    ON
   )
endif ()

ExternalProject_Add (eclips3
   ${_git_args}
   SOURCE_DIR       "${_repo}"
   BINARY_DIR       "${LIBS_DIR}/Eclips3/build"
   INSTALL_DIR      "${LIBS_DIR}/Eclips3/install"
   CMAKE_ARGS
      -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>
      -DCMAKE_BUILD_TYPE=${SNEEZE_CONFIG}
      -DECLIPS3_BUILD_TESTS=OFF
      ${ECLIPS3_EXTRA_ARGS}
      ${CROSS_COMPILE_ARGS}
   CMAKE_CACHE_ARGS
      ${CROSS_COMPILE_CACHE_ARGS}
)

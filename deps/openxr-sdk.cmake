if (SNEEZE_ENABLE_XR)
   set (_repo "${SNEEZE_DEP_REPO}/${DEP_FOLDER_openxr-sdk}")
   if (EXISTS "${_repo}/.git")
      set (_git_args)
   else ()
      set (_git_args
         GIT_REPOSITORY ${DEP_URL_openxr-sdk}
         GIT_TAG        ${DEP_REF_openxr-sdk}
         GIT_SHALLOW    ON
      )
   endif ()

   # Desktop links the loader statically. Android/Quest must ship
   # libopenxr_loader.so in the APK; the Meta store checker looks for that
   # shared library and reports "Horizon SDK not found" when it is absent.
   set (_openxr_dynamic_loader OFF)
   if (ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "Android")
      set (_openxr_dynamic_loader ON)
   endif ()

   ExternalProject_Add (openxr-sdk
      ${_git_args}
      SOURCE_DIR       "${_repo}"
      BINARY_DIR       "${LIBS_DIR}/OpenXR-SDK/build"
      INSTALL_DIR      "${LIBS_DIR}/OpenXR-SDK/install"
      CMAKE_ARGS
         -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>
         -DCMAKE_BUILD_TYPE=${SNEEZE_CONFIG}
         -DDYNAMIC_LOADER=${_openxr_dynamic_loader}
         -DBUILD_TESTS=OFF
         -DBUILD_API_LAYERS=OFF
         ${CROSS_COMPILE_ARGS}
      CMAKE_CACHE_ARGS
         ${CROSS_COMPILE_CACHE_ARGS}
   )
else ()
   add_custom_target (openxr-sdk)
endif ()

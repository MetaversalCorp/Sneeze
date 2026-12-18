# AVCaptureDevice.videoFieldOfView is unavailable on macOS and visionOS.
# Capture main still calls it from the shared Apple source. Skip that call
# there and use the size fallback. A no-op once Capture carries the guard.

if (NOT DEFINED SOURCE_DIR)
   message (FATAL_ERROR "capture-macos-fov: SOURCE_DIR is not set")
endif ()

set (_mm "${SOURCE_DIR}/src/Capture_Apple.mm")
if (NOT EXISTS "${_mm}")
   message (FATAL_ERROR "capture-macos-fov: missing ${_mm}")
endif ()

file (READ "${_mm}" _src)
string (REPLACE "\r\n" "\n" _src "${_src}")

string (FIND "${_src}" "TARGET_OS_OSX || TARGET_OS_VISION" _have)
if (_have LESS 0)
   set (_old "            if (!CAPTURE_PINHOLE::From_Hfov (pin, dim.width, dim.height, pFmt.videoFieldOfView))\n               CAPTURE_PINHOLE::From_Size (pin, dim.width, dim.height);")
   set (_new "#if TARGET_OS_OSX || TARGET_OS_VISION\n            CAPTURE_PINHOLE::From_Size (pin, dim.width, dim.height);\n#else\n            if (!CAPTURE_PINHOLE::From_Hfov (pin, dim.width, dim.height, pFmt.videoFieldOfView))\n               CAPTURE_PINHOLE::From_Size (pin, dim.width, dim.height);\n#endif")
   string (FIND "${_src}" "${_old}" _at)
   if (_at LESS 0)
      message (FATAL_ERROR "capture-macos-fov: expected videoFieldOfView call was not found")
   endif ()
   string (REPLACE "${_old}" "${_new}" _src "${_src}")
   file (WRITE "${_mm}" "${_src}")
endif ()

include_guard(GLOBAL)
# The bundled macOS font backend is built for macOS 14 and newer. Set this
# before project() initializes Apple's toolchain, including standalone C builds.
if(CMAKE_HOST_APPLE AND (NOT DEFINED DOC2STRUCT_UPSTREAM_FONTS OR DOC2STRUCT_UPSTREAM_FONTS))
    if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
        set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum supported macOS version")
    elseif(CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS "14.0")
        message(FATAL_ERROR "The font backend requires macOS 14.0 or newer; set CMAKE_OSX_DEPLOYMENT_TARGET accordingly")
    endif()
endif()

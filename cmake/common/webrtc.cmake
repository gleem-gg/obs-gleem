# libdatachannel, for the live video to the Overlay Editor. Built in rather than
# taken from OBS: its C++ interface changes between versions, and not every OBS
# comes with it. Needs only what OBS's dependencies have anyway.

include_guard(GLOBAL)

include(FetchContent)

set(USE_NICE OFF CACHE BOOL "" FORCE)
set(NO_WEBSOCKET ON CACHE BOOL "" FORCE)
set(NO_EXAMPLES ON CACHE BOOL "" FORCE)
set(NO_TESTS ON CACHE BOOL "" FORCE)
set(PREFER_SYSTEM_LIB OFF CACHE BOOL "" FORCE)
if(OS_LINUX)
  set(USE_MBEDTLS OFF CACHE BOOL "" FORCE)
else()
  set(USE_MBEDTLS ON CACHE BOOL "" FORCE)
endif()

FetchContent_Declare(
  libdatachannel
  GIT_REPOSITORY https://github.com/paullouisageneau/libdatachannel.git
  GIT_TAG
    4e4f4892dccb2a57fe3a490d0c9d958de4244e74 # v0.24.2
  GIT_SUBMODULES_RECURSE TRUE
  EXCLUDE_FROM_ALL
  SYSTEM
)

block()
  # Its own code is not held to this project's warnings.
  set(CMAKE_COMPILE_WARNING_AS_ERROR OFF)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  set(BUILD_SHARED_LIBS OFF)
  FetchContent_MakeAvailable(libdatachannel)
endblock()

foreach(
  _target
  IN
  ITEMS datachannel-static usrsctp juice juice-static srtp2
)
  if(TARGET ${_target})
    get_target_property(_type ${_target} TYPE)
    if(NOT _type STREQUAL "INTERFACE_LIBRARY")
      target_compile_options(${_target} PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/w,-w>)
      # usrsctp has its own struct inpcb, which clashes with the one in Apple's
      # modules. Xcode takes this from the target, not from the directory.
      set_target_properties(${_target} PROPERTIES XCODE_ATTRIBUTE_CLANG_ENABLE_MODULES NO)
    endif()
  endif()
endforeach()

# OBS's dependencies for Windows and macOS hold an older libdatachannel. Its
# headers must not be found before the ones of the version built here.
target_include_directories(
  datachannel-static
  BEFORE
  PRIVATE "${libdatachannel_SOURCE_DIR}/deps/libjuice/include" "${libdatachannel_SOURCE_DIR}/deps/libsrtp/include"
)
target_include_directories(${CMAKE_PROJECT_NAME} BEFORE PRIVATE "${libdatachannel_SOURCE_DIR}/include")

# Third-party code comes from cpmfile.json. Call lichii_dependency(name) in the folder that needs it.

set(CPM_USE_LOCAL_PACKAGES OFF)
# CPM's own source cache checks a hash only once: after a refused download it accepts an empty
# folder. We keep the archives instead, and CMake checks them at every configure.
set(CPM_SOURCE_CACHE "" CACHE STRING "Unused" FORCE)
set(LICHII_ARCHIVES "${LICHII_TOOLCHAIN_DIR}/archives" CACHE PATH "Downloaded dependencies")

# Keeps a valid archive, replaces a wrong one, and stops if the download has another hash.
function(lichii_download url file hash)
  file(LOCK "${LICHII_ARCHIVES}/lock" GUARD FUNCTION)
  file(DOWNLOAD "${url}" "${file}" EXPECTED_HASH "${hash}")
endfunction()

set(_cpm "${LICHII_ARCHIVES}/CPM-0.43.2.cmake")
lichii_download(https://github.com/cpm-cmake/CPM.cmake/releases/download/v0.43.2/CPM.cmake "${_cpm}"
  SHA256=49a3bef91ceb65bb66d57255e12d1ffd22abc2f6408fa9fe4534c544a2f232aa)
include("${_cpm}")

set(LICHII_CPMFILE "${PROJECT_SOURCE_DIR}/cpmfile.json")
set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${LICHII_CPMFILE}")

# Fields: repo (GitHub owner/name) or url, version (a tag or a commit), hash (SHA-512 of the
# archive), and optionally source_subdir, options and patches.
macro(lichii_dependency name)
  file(READ "${LICHII_CPMFILE}" _lichii_cpmfile)
  string(JSON _entry ERROR_VARIABLE _error GET "${_lichii_cpmfile}" "${name}")
  if(_error)
    message(FATAL_ERROR "cpmfile.json has no entry for ${name}")
  endif()
  foreach(_field repo url version hash source_subdir)
    string(JSON _${_field} ERROR_VARIABLE _error GET "${_entry}" ${_field})
    if(_error)
      set(_${_field} "")
    endif()
  endforeach()
  if(NOT _hash MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "cpmfile.json: ${name} has no SHA-512 hash")
  endif()
  if(NOT _url)
    set(_url "https://github.com/${_repo}/archive/${_version}.tar.gz")
  endif()

  set(_lists "")
  if(_source_subdir)
    list(APPEND _lists SOURCE_SUBDIR "${_source_subdir}")
  endif()
  foreach(_field options patches)
    string(JSON _count ERROR_VARIABLE _error LENGTH "${_entry}" ${_field})
    if(NOT _error AND _count GREATER 0)
      string(TOUPPER ${_field} _keyword)
      list(APPEND _lists ${_keyword})
      math(EXPR _last "${_count} - 1")
      foreach(_index RANGE ${_last})
        string(JSON _value GET "${_entry}" ${_field} ${_index})
        if(_field STREQUAL "patches")
          set(_value "${PROJECT_SOURCE_DIR}/${_value}")
        endif()
        list(APPEND _lists "${_value}")
      endforeach()
    endif()
  endforeach()

  if(ANDROID AND "${name}" STREQUAL "zstd")
    list(APPEND _lists OPTIONS "ANDROID_PLATFORM_LEVEL ${LICHII_ANDROID_API}")
  endif()

  string(REPLACE "/" "-" _archive "${name}-${_version}.tar.gz")
  set(_archive "${LICHII_ARCHIVES}/${_archive}")
  lichii_download("${_url}" "${_archive}" "SHA512=${_hash}")
  CPMAddPackage(NAME "${name}" URL "${_archive}" URL_HASH "SHA512=${_hash}" VERSION "${_version}"
    EXCLUDE_FROM_ALL YES SYSTEM YES ${_lists})
endmacro()

cmake_minimum_required(VERSION 3.28...3.30)

set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/ENV_Loader.cmake")

project(${_name} VERSION ${_version})

load_env_file(.env)

include(compilerconfig)
include(defaults)
include(helpers)

option(BUILD_RELAY "Build the standalone obs-relay server" ON)

list(APPEND CMAKE_PREFIX_PATH "$ENV{QT_DIR}/lib/cmake")

find_package(libobs REQUIRED)
find_package(obs-frontend-api REQUIRED)
find_package(Qt6 REQUIRED COMPONENTS Widgets Core Network)
if(BUILD_RELAY)
  find_package(spdlog REQUIRED)
  find_package(yaml-cpp REQUIRED)
endif()
find_package(magic_enum REQUIRED)
find_package(miniupnpc REQUIRED)
find_package(httplib REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(qr-code-generator REQUIRED)
find_package(
  FFmpeg
  REQUIRED
  COMPONENTS avcodec avformat avutil swscale swresample
)

if(OS_MACOS)
  use_macos_universal_conan_libraries()
endif()

if(OS_WINDOWS)
  get_property(_imported_targets DIRECTORY PROPERTY IMPORTED_TARGETS)
  foreach(_target IN LISTS _imported_targets)
    if(_target MATCHES "^Qt6::")
      set_target_properties(${_target} PROPERTIES MAP_IMPORTED_CONFIG_DEBUG Release)
    endif()
  endforeach()
  unset(_imported_targets)
endif()

add_subdirectory(common)
if(BUILD_RELAY)
  add_subdirectory(relay)
endif()
add_subdirectory(plugin/backend)
add_subdirectory(plugin/common)
add_subdirectory(plugin/frontend)
add_subdirectory(plugin/main)

target_compile_options(
  ${CMAKE_PROJECT_NAME}
  PRIVATE $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header -Wno-comma>
)
set_target_properties(
  ${CMAKE_PROJECT_NAME}
  PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON
)

if(DEFINED USER_PLUGIN_OBS_LOCATION)
  message(STATUS "OBS Location passed from Conan: ${USER_PLUGIN_OBS_LOCATION}")

  set(PLUGIN_RUNDIR_DATA "${CMAKE_BINARY_DIR}/plugin/main/rundir/$<CONFIG>/${CMAKE_PROJECT_NAME}")

  if(WIN32)
    set(OBS_PROGRAM_PATH "${USER_PLUGIN_OBS_LOCATION}/bin/64bit")
    set(OBS_PLUGIN_DEST "${USER_PLUGIN_OBS_LOCATION}/obs-plugins/64bit")
    set(OBS_PLUGIN_DATA_DEST "${USER_PLUGIN_OBS_LOCATION}/data/obs-plugins/${CMAKE_PROJECT_NAME}")
    cmake_path(NATIVE_PATH OBS_PROGRAM_PATH NORMALIZE OBS_PROGRAM_PATH_NATIVE)

    add_custom_target(
      run
      COMMAND
        powershell -NoProfile -ExecutionPolicy Bypass -Command
        "Get-Process -Name obs64 -ErrorAction SilentlyContinue | Stop-Process -Force; Start-Sleep -Seconds 1"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${OBS_PLUGIN_DEST}"
      COMMAND ${CMAKE_COMMAND} -E remove -f "${OBS_PLUGIN_DEST}/$<TARGET_FILE_NAME:${CMAKE_PROJECT_NAME}>"
      COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:${CMAKE_PROJECT_NAME}>" "${OBS_PLUGIN_DEST}/"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${OBS_PLUGIN_DATA_DEST}"
      COMMAND ${CMAKE_COMMAND} -E copy_directory "${PLUGIN_RUNDIR_DATA}" "${OBS_PLUGIN_DATA_DEST}"
      COMMAND
        powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_SOURCE_DIR}/cmake/windows/run-obs.ps1" -ObsBinDir
        "${OBS_PROGRAM_PATH_NATIVE}"
      COMMENT "Deploying plugin and launching OBS..."
      DEPENDS ${CMAKE_PROJECT_NAME}
      USES_TERMINAL
      VERBATIM
    )
  elseif(APPLE)
    set(OBS_PROGRAM_PATH "${USER_PLUGIN_OBS_LOCATION}/OBS.app/Contents/MacOS/OBS")
    set(OBS_PLUGIN_DEST "$ENV{HOME}/Library/Application Support/obs-studio/plugins/${CMAKE_PROJECT_NAME}/bin")
    set(OBS_PLUGIN_DATA_DEST "$ENV{HOME}/Library/Application Support/obs-studio/plugins/${CMAKE_PROJECT_NAME}/data")

    add_custom_target(
      run
      COMMAND ${CMAKE_COMMAND} -E make_directory "${OBS_PLUGIN_DEST}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${OBS_PLUGIN_DATA_DEST}"
      COMMAND ${CMAKE_COMMAND} -E remove -f "${OBS_PLUGIN_DEST}/$<TARGET_FILE_NAME:${CMAKE_PROJECT_NAME}>"
      COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:${CMAKE_PROJECT_NAME}>" "${OBS_PLUGIN_DEST}/"
      COMMAND ${CMAKE_COMMAND} -E copy_directory "${PLUGIN_RUNDIR_DATA}" "${OBS_PLUGIN_DATA_DEST}"
      COMMAND "${OBS_PROGRAM_PATH}"
      COMMENT "Deploying plugin and launching OBS..."
      DEPENDS ${CMAKE_PROJECT_NAME}
    )
  else()
    set(OBS_PROGRAM_PATH "${USER_PLUGIN_OBS_LOCATION}")
    set(OBS_PLUGIN_DEST "$ENV{HOME}/.config/obs-studio/plugins/${CMAKE_PROJECT_NAME}/bin/64bit")
    set(OBS_PLUGIN_DATA_DEST "$ENV{HOME}/.config/obs-studio/plugins/${CMAKE_PROJECT_NAME}/data")

    add_custom_target(
      run
      COMMAND pkill -x obs || true
      COMMAND ${CMAKE_COMMAND} -E make_directory "${OBS_PLUGIN_DEST}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${OBS_PLUGIN_DATA_DEST}"
      COMMAND ${CMAKE_COMMAND} -E remove -f "${OBS_PLUGIN_DEST}/$<TARGET_FILE_NAME:${CMAKE_PROJECT_NAME}>"
      COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:${CMAKE_PROJECT_NAME}>" "${OBS_PLUGIN_DEST}/"
      COMMAND ${CMAKE_COMMAND} -E copy_directory "${PLUGIN_RUNDIR_DATA}" "${OBS_PLUGIN_DATA_DEST}"
      COMMAND "${OBS_PROGRAM_PATH}"
      COMMENT "Deploying plugin and launching OBS..."
      DEPENDS ${CMAKE_PROJECT_NAME}
    )
  endif()
endif()

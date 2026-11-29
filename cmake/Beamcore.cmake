option(TS_BUNDLE_BEAMCORE "Include the Beamcore agent and its Erlang runtime" ON)
set(TS_BEAMCORE_ROOT "" CACHE PATH "Use a prebuilt Beamcore OTP release instead of building it")
if(NOT TS_BUNDLE_BEAMCORE)
    return()
endif()
if(TS_BEAMCORE_ROOT)
    get_filename_component(TS_BEAMCORE_ROOT "${TS_BEAMCORE_ROOT}" ABSOLUTE)
    if(NOT EXISTS "${TS_BEAMCORE_ROOT}/releases")
        message(FATAL_ERROR "TS_BEAMCORE_ROOT must be a complete OTP release")
    endif()
    add_custom_target(veyra_beamcore_runtime)
else()
    if(WIN32)
        find_program(TS_MIX_EXECUTABLE NAMES mix.bat REQUIRED)
    else()
        find_program(TS_MIX_EXECUTABLE NAMES mix REQUIRED)
    endif()
    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif()
    include(ExternalProject)
    set(TS_BEAMCORE_ROOT "${CMAKE_CURRENT_BINARY_DIR}/beamcore-source/src/beamcore/_build/prod/rel/beamcore")
    ExternalProject_Add(veyra_beamcore_runtime
        PREFIX "${CMAKE_CURRENT_BINARY_DIR}/beamcore-source"
        SOURCE_DIR "${CMAKE_CURRENT_BINARY_DIR}/beamcore-source/src/beamcore"
        URL "https://api.github.com/repos/beamcore/agent/tarball/b3fdf3f68f821859a9c717e41c7a54312c506991"
        URL_HASH SHA256=9f1b70f5e1990aa317839ee0b72be40775cd9e0f07f482b9fc6af83c3c8fefbe
        CONFIGURE_COMMAND "${CMAKE_COMMAND}" "-DTS_SOURCE=<SOURCE_DIR>" "-DTS_MIX=${TS_MIX_EXECUTABLE}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildBeamcore.cmake"
        BUILD_COMMAND ""
        INSTALL_COMMAND ""
        BUILD_IN_SOURCE TRUE)
endif()
add_dependencies(VeyraIDE veyra_beamcore_runtime)
if(APPLE)
    set(TS_BEAMCORE_OUTPUT "$<TARGET_FILE_DIR:VeyraIDE>/../Resources/beamcore")
elseif(WIN32)
    set(TS_BEAMCORE_OUTPUT "$<TARGET_FILE_DIR:VeyraIDE>/beamcore")
else()
    set(TS_BEAMCORE_OUTPUT "$<TARGET_FILE_DIR:VeyraIDE>/beamcore")
endif()
add_custom_target(veyra_beamcore_assets
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${TS_BEAMCORE_ROOT}" "${TS_BEAMCORE_OUTPUT}"
    DEPENDS veyra_beamcore_runtime VERBATIM)
add_dependencies(VeyraIDE veyra_beamcore_assets)
if(UNIX AND NOT APPLE)
    install(DIRECTORY "${TS_BEAMCORE_ROOT}/" DESTINATION share/VeyraIDE/beamcore USE_SOURCE_PERMISSIONS)
endif()
if(WIN32)
    add_executable(veyra_beamcore_launcher tools/beamcore_launcher.cpp)
    if(MSVC)
        set_property(TARGET veyra_beamcore_launcher PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
    add_dependencies(veyra_beamcore_assets veyra_beamcore_launcher)
    add_custom_command(TARGET veyra_beamcore_assets POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:veyra_beamcore_launcher>" "${TS_BEAMCORE_OUTPUT}/bin/beamcore.exe"
        VERBATIM)
endif()

project(DBPPluginODE LANGUAGES C CXX)

# Build vendored ODE 0.16 as single-precision static lib matching DBP's x64 CRT.
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(ODE_DOUBLE_PRECISION OFF CACHE BOOL "" FORCE)
set(ODE_WITH_DEMOS OFF CACHE BOOL "" FORCE)
set(ODE_WITH_TESTS OFF CACHE BOOL "" FORCE)
set(ODE_WITH_OPCODE ON CACHE BOOL "" FORCE)
set(ODE_NO_BUILTIN_THREADING_IMPL OFF CACHE BOOL "" FORCE)
if(NOT TARGET ODE)
    add_subdirectory("${CMAKE_SOURCE_DIR}/SDK/ODE/ode" "${CMAKE_BINARY_DIR}/external/ode" EXCLUDE_FROM_ALL)
    # Match the plugin's ASan instrumentation and MSVC STL annotations.
    dbp_enable_sanitizers(ODE)
    if(MSVC)
        # Keep vendored ODE pristine; silence upstream /W4 noise only on the ODE target.
        target_compile_options(ODE PRIVATE /wd4100 /wd4127 /wd4189 /wd4244 /wd4245 /wd4267 /wd4305 /wd4310 /wd4389 /wd4456 /wd4457 /wd4458 /wd4505 /wd4701 /wd4702 /wd4706 /wd4996)
    endif()
endif()

set(ODE_SOURCES
    ODEPhysics.CPP
    ODEDescriptor.cpp
    sODEBone.cpp
    sODEJoint.cpp
    sODERagdoll.cpp
    ODE.rc
    "${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Data/CDataC.cpp"
    "${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Core/globstruct.cpp"
    "${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Error/CError.cpp"
)

add_library(dbp_plugin_ode SHARED ${ODE_SOURCES})
dbp_apply_legacy_cpp_options(dbp_plugin_ode)

set_target_properties(dbp_plugin_ode PROPERTIES
    OUTPUT_NAME "DBProODEDebug"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/plugins"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/plugins"
)

target_compile_definitions(dbp_plugin_ode PRIVATE
    WIN32
    _WINDOWS
    _MBCS
    _CRT_SECURE_NO_WARNINGS
)

target_include_directories(dbp_plugin_ode PUBLIC
    .
    "${CMAKE_SOURCE_DIR}/SDK/DB3"
    "${CMAKE_SOURCE_DIR}/SDK/ODE/ode/include"
    "${CMAKE_BINARY_DIR}/external/ode/include"
    "${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared"
    "${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Core"
    "${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Error"
    "${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Data"
    "${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Objects"
    "${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared/DBOFormat"
    ${DXSDK_INCLUDE_DIR}
)

if(DXSDK_LIBRARY_DIR)
    target_link_directories(dbp_plugin_ode PRIVATE ${DXSDK_LIBRARY_DIR})
endif()

target_link_libraries(dbp_plugin_ode PRIVATE
    ODE
    winmm
    d3d9
    d3dx9
    dxguid
    gdi32
    user32
    advapi32
)

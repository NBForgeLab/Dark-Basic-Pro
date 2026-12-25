project(DBPPluginImage LANGUAGES C CXX)

set(IMAGE_SOURCES
    CImageC.cpp
    ImageDescriptor.cpp
    "${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Core/globstruct.cpp"
    "${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Error/CError.cpp"
    "${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/DarkSDK/Image/Image.rc"
)

add_library(dbp_plugin_image SHARED ${IMAGE_SOURCES})
dbp_apply_legacy_cpp_options(dbp_plugin_image)

set_target_properties(dbp_plugin_image PROPERTIES
    OUTPUT_NAME "DBProImageDebug"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/plugins"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/plugins"
)

target_compile_definitions(dbp_plugin_image PRIVATE
    WIN32
    _WINDOWS
    DIRECTINPUT_VERSION=0x0800
    _MBCS
    _CRT_SECURE_NO_WARNINGS
    # Iterator debugging off for the whole target: CImageC.cpp has always
    # built this way, and mixing levels across TUs breaks the link
    # (LNK2038 _ITERATOR_DEBUG_LEVEL). Extends the file's setting to the
    # shared TUs (globstruct/CError copies) compiled into this DLL only.
    _HAS_ITERATOR_DEBUGGING=0
)

target_include_directories(dbp_plugin_image PUBLIC
    .
    ${CMAKE_SOURCE_DIR}/SDK/BaseClasses
    ${CMAKE_SOURCE_DIR}/SDK/DB3
    ${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared
    ${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Core
    ${CMAKE_SOURCE_DIR}/Dark Basic Public Shared/Dark Basic Pro SDK/Shared/Error
    ${DXSDK_INCLUDE_DIR}
)

if(DXSDK_LIBRARY_DIR)
    target_link_directories(dbp_plugin_image PRIVATE ${DXSDK_LIBRARY_DIR})
endif()

target_link_libraries(dbp_plugin_image PRIVATE
    d3d9
    d3dx9
    dxguid
    gdi32
    user32
    advapi32
)

# The embed library: the core behind the C interface of include/unrealng_embed.h, for the iOS client's Xcode project
# (scripts/build.sh bundles it with the core's static libraries into UnrealNGCore.xcframework)

add_library(unrealng_embed STATIC
    src/embed_api.cpp
    src/embed_audio.cpp
    src/embed_audio.h
    src/embed_controllers.cpp
    src/embed_controllers.h
    include/unrealng_embed.h
)

target_include_directories(unrealng_embed
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/core/src
        ${CMAKE_BINARY_DIR}/generated
)

target_link_libraries(unrealng_embed PRIVATE unrealng::core)

# The signature hook of the game profiles (core/swsignature: the loaded program's keys)
if (TARGET unrealng::swsignature)
    target_link_libraries(unrealng_embed PRIVATE unrealng::swsignature)
endif ()

if (ENABLE_AUTOMATION)
    target_compile_definitions(unrealng_embed PRIVATE ENABLE_AUTOMATION)
    target_include_directories(unrealng_embed PRIVATE ${CMAKE_SOURCE_DIR}/core/automation)
    target_link_libraries(unrealng_embed PRIVATE unrealng::automation)
endif ()

# RFC 6455 framing shared by the WebSocket clients that do not link the core (the Stream Deck companion, TTD Studio):
# handshake key, frame encode / decode, ws:// URL parsing. Standard library only, no sockets.
if (TARGET unreal-wsframe)
    return()
endif ()
add_library(unreal-wsframe STATIC ${CMAKE_CURRENT_LIST_DIR}/src/frame.cpp)
target_include_directories(unreal-wsframe PUBLIC ${CMAKE_CURRENT_LIST_DIR}/include)
target_compile_features(unreal-wsframe PUBLIC cxx_std_20)
if (MSVC)
    target_compile_options(unreal-wsframe PRIVATE /W4)
else ()
    target_compile_options(unreal-wsframe PRIVATE -Wall -Wextra)
endif ()

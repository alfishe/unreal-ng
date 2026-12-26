# Writes a SPIR-V module as a C++ array of 32-bit words (the module's little-endian words):
#
#   cmake -DINPUT=<module.spv> -DOUTPUT=<header.h> -DNAME=<array name> -P EmbedSpirv.cmake

file(READ "${INPUT}" hex HEX)
string(LENGTH "${hex}" length)
math(EXPR remainder "${length} % 8")
if(length EQUAL 0 OR NOT remainder EQUAL 0)
    message(FATAL_ERROR "${INPUT} is not a SPIR-V module (${length} hex digits)")
endif()
string(REGEX REPLACE "(..)(..)(..)(..)" "0x\\4\\3\\2\\1u,\n" words "${hex}")
file(WRITE "${OUTPUT}.tmp" "// Generated from ${INPUT} by EmbedSpirv.cmake: do not edit\n#pragma once\n#include <cstdint>\nalignas(4) static const uint32_t ${NAME}[] = {\n${words}};\n")
# Replaced only when it changed, so the sources that include it are not rebuilt for nothing
configure_file("${OUTPUT}.tmp" "${OUTPUT}" COPYONLY)
file(REMOVE "${OUTPUT}.tmp")

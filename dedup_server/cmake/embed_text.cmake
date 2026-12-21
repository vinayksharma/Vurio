# Turns one text file into a C++ raw string literal, for #include.
#
#   cmake -DIN=<file> -DOUT=<file.inc> -DTAG=<delimiter> -P embed_text.cmake
file(READ "${IN}" body)
string(FIND "${body}" ")${TAG}\"" clash)
if(NOT clash EQUAL -1)
    message(FATAL_ERROR "${IN}: contains the raw-string terminator )${TAG}\"")
endif()
file(WRITE "${OUT}" "R\"${TAG}(${body})${TAG}\"\n")

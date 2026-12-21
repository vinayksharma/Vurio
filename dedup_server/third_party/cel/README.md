# CEL (cel-cpp) build inputs

`cmake/cel.cmake` builds Google's cel-cpp with CMake; cel-cpp itself ships
Bazel files only. Its sources are fetched at a pinned commit, not stored
here. This folder holds what the fetch does not provide:

- `sources.txt`: the cel-cpp `.cc` files the server needs, one per line,
  relative to the cel-cpp checkout.
- `parser/internal/Cel*.{h,cpp}`: the parser ANTLR 4.13.2 generates from
  cel-cpp's `parser/internal/Cel.g4` (namespace `cel_parser_internal`).

## Moving the pin

1. Change `GIT_TAG` for `cel_cpp` in `cmake/cel.cmake`; set `cel_spec` to
   the version cel-cpp's `MODULE.bazel` names.
2. Regenerate the parser, in a copy of `parser/internal/`:
   `java -jar antlr-4.13.2-complete.jar -Dlanguage=Cpp -no-listener -visitor -package cel_parser_internal Cel.g4`
   and copy the `Cel*.h` and `Cel*.cpp` files here. The ANTLR version must
   match the installed `antlr4-cpp-runtime`.
3. Rebuild `sources.txt`: starting from the headers `src/adjustments/condition.cpp`
   includes, follow every quoted `#include` inside the checkout, and for each
   header reached take the `.cc` beside it. Test and benchmark files are
   never reached this way.
4. Build as C++17. Under C++20 `base/attribute.cc` does not compile against
   an abseil built for C++17.

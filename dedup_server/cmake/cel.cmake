# SPEC-1 (docs/todo_pipeline_spec.md): CEL, the language a pipeline's
# conditions are written in, from Google's reference implementation cel-cpp.
#
# cel-cpp ships Bazel build files only, so this file is its CMake build:
#   - the sources are fetched at a pinned commit (same cache as llama.cpp);
#   - third_party/cel/sources.txt lists the files a compile-check-evaluate
#     program needs (183 of ~330), found by following includes;
#   - third_party/cel/parser/internal/Cel*.{h,cpp} is the parser ANTLR 4.13.2
#     generates from cel-cpp's parser/internal/Cel.g4, committed so a build
#     needs neither Java nor the ANTLR tool;
#   - the three cel.expr protos come from cel-spec at the tag cel-cpp pins.
# third_party/cel/README.md says how to move the pin.
#
# Needs from Homebrew: antlr4-cpp-runtime (abseil, protobuf and re2 come with
# gRPC; yaml-cpp is already a dependency).

include(FetchContent)
FetchContent_Declare(
    cel_cpp
    GIT_REPOSITORY https://github.com/google/cel-cpp.git
    GIT_TAG f8d2a842483a2f0d6a73fcd1827437259a3f0d92
    SOURCE_SUBDIR _no_cmake_here
)
FetchContent_Declare(
    cel_spec
    GIT_REPOSITORY https://github.com/cel-expr/cel-spec.git
    GIT_TAG ba58ae5007845f3a1279b488cdeb79645ce958bb # v0.25.3
    SOURCE_SUBDIR _no_cmake_here
)
FetchContent_MakeAvailable(cel_cpp cel_spec)

find_package(Protobuf CONFIG REQUIRED)
find_package(absl CONFIG REQUIRED)
find_package(re2 CONFIG REQUIRED)
find_path(ANTLR4_INCLUDE_DIR antlr4-runtime.h PATH_SUFFIXES antlr4-runtime REQUIRED)
find_library(ANTLR4_LIBRARY antlr4-runtime REQUIRED)

set(CEL_VENDOR_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cel)
set(CEL_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/cel_generated)
file(MAKE_DIRECTORY ${CEL_GEN_DIR}/internal)

# cel.expr protos → C++.
set(CEL_PROTO_ROOT ${cel_spec_SOURCE_DIR}/proto)
set(CEL_PROTO_NAMES syntax checked value)
set(CEL_PROTO_SRCS)
set(CEL_PROTO_FILES)
foreach(name IN LISTS CEL_PROTO_NAMES)
    list(APPEND CEL_PROTO_FILES ${CEL_PROTO_ROOT}/cel/expr/${name}.proto)
    list(APPEND CEL_PROTO_SRCS ${CEL_GEN_DIR}/cel/expr/${name}.pb.cc)
endforeach()
add_custom_command(
    OUTPUT ${CEL_PROTO_SRCS}
    COMMAND ${PROTOC_EXECUTABLE} --cpp_out=${CEL_GEN_DIR} -I ${CEL_PROTO_ROOT} ${CEL_PROTO_FILES}
    DEPENDS ${CEL_PROTO_FILES}
    COMMENT "Generating cel.expr protocol classes"
)

# The descriptor sets cel-cpp embeds (Bazel: cel_cc_embed): the bytes of a
# FileDescriptorSet as a comma-separated list.
function(cel_embed_descriptor_set name)
    set(binary ${CEL_GEN_DIR}/${name}.binarypb)
    execute_process(
        COMMAND ${PROTOC_EXECUTABLE} --include_imports --descriptor_set_out=${binary} ${ARGN}
        RESULT_VARIABLE failed
    )
    if(failed)
        message(FATAL_ERROR "cel: could not build the ${name} descriptor set")
    endif()
    file(READ ${binary} hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1, " bytes "${hex}")
    file(WRITE ${CEL_GEN_DIR}/internal/${name}_descriptor_set_embed.inc "${bytes}\n")
endfunction()
cel_embed_descriptor_set(empty google/protobuf/empty.proto)
cel_embed_descriptor_set(minimal
    google/protobuf/any.proto google/protobuf/duration.proto google/protobuf/struct.proto
    google/protobuf/timestamp.proto google/protobuf/wrappers.proto)

file(STRINGS ${CEL_VENDOR_DIR}/sources.txt CEL_RELATIVE_SOURCES)
set(CEL_SOURCES)
foreach(source IN LISTS CEL_RELATIVE_SOURCES)
    list(APPEND CEL_SOURCES ${cel_cpp_SOURCE_DIR}/${source})
endforeach()
file(GLOB CEL_PARSER_SOURCES ${CEL_VENDOR_DIR}/parser/internal/*.cpp)

add_library(vurio_cel STATIC ${CEL_SOURCES} ${CEL_PARSER_SOURCES} ${CEL_PROTO_SRCS})
set_target_properties(vurio_cel PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
# SYSTEM: its headers are not ours to fix, so they raise no warnings in our code.
target_include_directories(vurio_cel SYSTEM PUBLIC
    ${cel_cpp_SOURCE_DIR} ${CEL_VENDOR_DIR} ${CEL_GEN_DIR} ${ANTLR4_INCLUDE_DIR})
target_compile_options(vurio_cel PRIVATE -w)
target_link_libraries(vurio_cel PUBLIC
    protobuf::libprotobuf re2::re2 yaml-cpp::yaml-cpp ${ANTLR4_LIBRARY}
    absl::base absl::status absl::status_builder absl::statusor absl::strings absl::str_format
    absl::flat_hash_map absl::flat_hash_set absl::btree absl::cord absl::time absl::span
    absl::optional absl::variant absl::any_invocable absl::function_ref absl::log absl::check
    absl::die_if_null absl::hash absl::synchronization absl::no_destructor absl::overload
    absl::fixed_array absl::inlined_vector absl::bits absl::numeric absl::int128 absl::utility
    absl::memory)

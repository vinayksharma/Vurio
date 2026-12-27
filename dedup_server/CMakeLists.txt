cmake_minimum_required(VERSION 3.16)
project(MediaDedupServer VERSION 1.0.0 LANGUAGES C CXX) # C: ggml (llama.cpp)

# Set C++ standard
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Set build type if not specified
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# Output directories
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# Find Poco packages
find_package(Poco REQUIRED COMPONENTS Foundation Data DataSQLite Util Net JSON)

# On macOS, set Poco paths if not found by find_package
if(APPLE)
    if(NOT Poco_FOUND)
        set(POCO_ROOT "/opt/homebrew")
        if(EXISTS "${POCO_ROOT}/include/Poco")
            set(Poco_INCLUDE_DIRS "${POCO_ROOT}/include")
            set(Poco_LIBRARY_DIRS "${POCO_ROOT}/lib")
            message(STATUS "Using Poco from Homebrew: ${POCO_ROOT}")
        endif()
    endif()
endif()

# Find SQLite3 (prefer Homebrew on macOS so load_extension is available for vector index)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SQLITE3 REQUIRED sqlite3)
if(APPLE)
    find_path(SQLITE3_HB_INCLUDE NAMES sqlite3.h PATHS /opt/homebrew/opt/sqlite/include /opt/homebrew/include NO_DEFAULT_PATH)
    find_library(SQLITE3_HB_LIB NAMES sqlite3 PATHS /opt/homebrew/opt/sqlite/lib /opt/homebrew/lib NO_DEFAULT_PATH)
    if(SQLITE3_HB_INCLUDE AND SQLITE3_HB_LIB)
        set(SQLITE3_INCLUDE_DIRS ${SQLITE3_HB_INCLUDE})
        set(SQLITE3_LIBRARIES ${SQLITE3_HB_LIB})
        message(STATUS "Using Homebrew SQLite for load_extension support: ${SQLITE3_HB_LIB}")
    endif()
endif()

# Find gRPC and Protobuf
pkg_check_modules(GRPC REQUIRED grpc++)
pkg_check_modules(PROTOBUF REQUIRED protobuf)

find_program(PROTOC_EXECUTABLE protoc)
find_program(GRPC_CPP_PLUGIN_EXECUTABLE grpc_cpp_plugin)

if(NOT PROTOC_EXECUTABLE OR NOT GRPC_CPP_PLUGIN_EXECUTABLE)
    message(FATAL_ERROR "protoc or grpc_cpp_plugin not found!")
endif()

set(PROTO_SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/api)
set(PROTO_BUILD_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
file(MAKE_DIRECTORY ${PROTO_BUILD_DIR})

add_custom_command(
    OUTPUT ${PROTO_BUILD_DIR}/dedup.pb.cc ${PROTO_BUILD_DIR}/dedup.pb.h
           ${PROTO_BUILD_DIR}/dedup.grpc.pb.cc ${PROTO_BUILD_DIR}/dedup.grpc.pb.h
    COMMAND ${PROTOC_EXECUTABLE}
    ARGS --cpp_out=${PROTO_BUILD_DIR}
         --grpc_out=${PROTO_BUILD_DIR}
         --plugin=protoc-gen-grpc=${GRPC_CPP_PLUGIN_EXECUTABLE}
         -I ${PROTO_SRC_DIR}
         ${PROTO_SRC_DIR}/dedup.proto
    DEPENDS ${PROTO_SRC_DIR}/dedup.proto
)
# BROKER-1: instance-discovery contract, kept in its own file because it must
# stay wire compatible between builds of different commits.
add_custom_command(
    OUTPUT ${PROTO_BUILD_DIR}/broker.pb.cc ${PROTO_BUILD_DIR}/broker.pb.h
           ${PROTO_BUILD_DIR}/broker.grpc.pb.cc ${PROTO_BUILD_DIR}/broker.grpc.pb.h
    COMMAND ${PROTOC_EXECUTABLE}
    ARGS --cpp_out=${PROTO_BUILD_DIR}
         --grpc_out=${PROTO_BUILD_DIR}
         --plugin=protoc-gen-grpc=${GRPC_CPP_PLUGIN_EXECUTABLE}
         -I ${PROTO_SRC_DIR}
         ${PROTO_SRC_DIR}/broker.proto
    DEPENDS ${PROTO_SRC_DIR}/broker.proto
)
include_directories(${PROTO_BUILD_DIR})

# VER-1: compute the build version from git and (re)write the generated
# embeddings for BOTH the C++ server and the Swift client. Runs once at
# configure so a fresh build finds the header, and again on every build via
# the custom target below; the script only touches files whose content
# changed, so unchanged trees do not recompile.
execute_process(
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/gen_version_info.sh
            ${CMAKE_CURRENT_SOURCE_DIR}/..
    RESULT_VARIABLE GEN_VERSION_RESULT
)
if(NOT GEN_VERSION_RESULT EQUAL 0)
    message(FATAL_ERROR "gen_version_info.sh failed (bad or missing version.rules?)")
endif()
add_custom_target(gen_version_info ALL
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/gen_version_info.sh
            ${CMAKE_CURRENT_SOURCE_DIR}/..
    BYPRODUCTS ${CMAKE_CURRENT_SOURCE_DIR}/generated/version_info.hpp
    COMMENT "VER-1: computing build version from git"
)

# Starter recipes: assets/recipes/*.json are embedded into the binary through
# a generated include that src/adjustments/recipe_store.cpp reads. Regenerated
# when a file there changes; CONFIGURE_DEPENDS picks up added or removed files.
set(BUILTIN_RECIPES_DIR ${CMAKE_CURRENT_SOURCE_DIR}/assets/recipes)
set(BUILTIN_RECIPES_INC ${CMAKE_BINARY_DIR}/embedded/builtin_recipes.inc)
file(GLOB BUILTIN_RECIPE_FILES CONFIGURE_DEPENDS ${BUILTIN_RECIPES_DIR}/*.json)
add_custom_command(
    OUTPUT ${BUILTIN_RECIPES_INC}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/embedded
    COMMAND ${CMAKE_COMMAND} -DRECIPES_DIR=${BUILTIN_RECIPES_DIR} -DOUT=${BUILTIN_RECIPES_INC}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_recipes.cmake
    DEPENDS ${BUILTIN_RECIPE_FILES} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_recipes.cmake
    COMMENT "Embedding starter recipes from assets/recipes"
    VERBATIM
)
# CATCHUP-3: the lens profiles (assets/lens_profiles/lensfun.json, Lensfun's
# calibrations, CC BY-SA 3.0) are embedded the same way, for
# src/adjustments/lens_profiles.cpp. They ride on the recipes' target so
# everything that waits for one has the other.
set(LENS_PROFILES_JSON ${CMAKE_CURRENT_SOURCE_DIR}/assets/lens_profiles/lensfun.json)
set(LENS_PROFILES_INC ${CMAKE_BINARY_DIR}/embedded/lens_profiles.inc)
add_custom_command(
    OUTPUT ${LENS_PROFILES_INC}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/embedded
    COMMAND ${CMAKE_COMMAND} -DIN=${LENS_PROFILES_JSON} -DOUT=${LENS_PROFILES_INC} -DTAG=VLENS
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_text.cmake
    DEPENDS ${LENS_PROFILES_JSON} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_text.cmake
    COMMENT "Embedding the lens profiles"
    VERBATIM
)
# API-FIX-1: what each tool and parameter is for, in words
# (assets/tool_help.json), embedded for src/adjustments/tool_help.cpp.
set(TOOL_HELP_JSON ${CMAKE_CURRENT_SOURCE_DIR}/assets/tool_help.json)
set(TOOL_HELP_INC ${CMAKE_BINARY_DIR}/embedded/tool_help.inc)
add_custom_command(
    OUTPUT ${TOOL_HELP_INC}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/embedded
    COMMAND ${CMAKE_COMMAND} -DIN=${TOOL_HELP_JSON} -DOUT=${TOOL_HELP_INC} -DTAG=VHELP
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_text.cmake
    DEPENDS ${TOOL_HELP_JSON} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_text.cmake
    COMMENT "Embedding the tool descriptions"
    VERBATIM
)
add_custom_target(gen_builtin_recipes DEPENDS ${BUILTIN_RECIPES_INC} ${LENS_PROFILES_INC} ${TOOL_HELP_INC})

# Find yaml-cpp
find_package(yaml-cpp REQUIRED)

# Find ImageMagick++
find_package(PkgConfig REQUIRED)
pkg_check_modules(ImageMagick++ REQUIRED Magick++)

# Set ImageMagick++ compile definitions
add_definitions(-DMAGICKCORE_QUANTUM_DEPTH=16)
add_definitions(-DMAGICKCORE_HDRI_ENABLE=1)

# Find LibRaw for RAW file validation
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBRAW REQUIRED libraw)
if(LIBRAW_FOUND)
    message(STATUS "LibRaw found: ${LIBRAW_VERSION}")
    message(STATUS "LibRaw libraries: ${LIBRAW_LIBRARIES}")
    message(STATUS "LibRaw library dirs: ${LIBRAW_LIBRARY_DIRS}")
endif()

# Find libtiff for TIFF file validation
pkg_check_modules(LIBTIFF REQUIRED libtiff-4)
if(LIBTIFF_FOUND)
    message(STATUS "libtiff found: ${LIBTIFF_VERSION}")
endif()

# CHAIN-6 (docs/todo_tool_chain.md §8): libexif carries a source's EXIF into
# its exports (orientation and thumbnail removed, Software set).
pkg_check_modules(LIBEXIF REQUIRED libexif)
if(LIBEXIF_FOUND)
    message(STATUS "libexif found: ${LIBEXIF_VERSION}")
endif()

# CHAIN-1 (docs/todo_tool_chain.md §5.1): OpenCV is the engine every edited
# render goes through, so it is required. HAVE_OPENCV stays defined for the
# older optional code paths.
find_package(OpenCV REQUIRED)
message(STATUS "OpenCV found: ${OpenCV_VERSION}")
include_directories(${OpenCV_INCLUDE_DIRS})
add_definitions(-DHAVE_OPENCV)

# Keep FetchContent downloads OUTSIDE the build tree.
#
# CMake shallow-clones llama.cpp by TAG, and a shallow clone of a tag forces
# `--depth 1 --no-single-branch` — i.e. the tip of EVERY branch of a large,
# very active repo. Measured here: ~290 MB, ~5 minutes. With the default
# base dir (${CMAKE_BINARY_DIR}/_deps) a single `rm -rf build` throws that
# away and pays it again. Parking it under the user cache means the download
# survives any wipe of the build directory and is shared by every build dir.
#
# Override with -DFETCHCONTENT_BASE_DIR=<path> (an explicit -D or an existing
# cache entry wins: the set() below is not FORCEd). Add
# -DFETCHCONTENT_FULLY_DISCONNECTED=ON to forbid network access once the
# cache is populated. MUST precede include(FetchContent), which is what
# establishes the default.
if(NOT DEFINED FETCHCONTENT_BASE_DIR)
    if(DEFINED ENV{XDG_CACHE_HOME})
        set(_vurio_cache_root "$ENV{XDG_CACHE_HOME}")
    elseif(DEFINED ENV{HOME})
        set(_vurio_cache_root "$ENV{HOME}/.cache")
    else()
        # No usable home (some CI images): fall back to CMake's own default.
        set(_vurio_cache_root "")
    endif()
    if(_vurio_cache_root)
        set(FETCHCONTENT_BASE_DIR "${_vurio_cache_root}/vurio/deps" CACHE PATH
            "Where FetchContent stores fetched dependencies; outside the build tree so cleans keep them")
        message(STATUS "FetchContent cache: ${FETCHCONTENT_BASE_DIR} (survives 'rm -rf build')")
    endif()
endif()

# QP-1b: llama.cpp for the LLM query structurer, pinned via FetchContent.
# Metal is on by default on Apple Silicon; the shader library is embedded so
# no runtime .metal file lookup is needed. Only libllama is built.
include(FetchContent)
set(LLAMA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_SERVER OFF CACHE BOOL "" FORCE)
set(LLAMA_CURL OFF CACHE BOOL "" FORCE)
set(GGML_METAL_EMBED_LIBRARY ON CACHE BOOL "" FORCE)
FetchContent_Declare(
    llama_cpp
    GIT_REPOSITORY https://github.com/ggerganov/llama.cpp.git
    GIT_TAG b4589
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(llama_cpp)

# SPEC-1 (docs/todo_pipeline_spec.md): CEL for pipeline conditions
# (cmake/cel.cmake), the published environment in spec/pipeline/v1, and the
# condition engine on top of them. A library of its own so the server and
# the tests link one copy.
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/cel.cmake)
set(VURIO_SPEC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/spec)
set(PIPELINE_ENV_PROTO ${VURIO_SPEC_DIR}/pipeline/v1/environment.proto)
set(PIPELINE_ENV_YAML ${VURIO_SPEC_DIR}/pipeline/v1/environment.yaml)
set(PIPELINE_ENV_PB ${PROTO_BUILD_DIR}/pipeline/v1/environment.pb.cc)
set(PIPELINE_ENV_INC ${CMAKE_BINARY_DIR}/embedded/pipeline_environment.inc)
add_custom_command(
    OUTPUT ${PIPELINE_ENV_PB} ${PROTO_BUILD_DIR}/pipeline/v1/environment.pb.h
    COMMAND ${PROTOC_EXECUTABLE} --cpp_out=${PROTO_BUILD_DIR} -I ${VURIO_SPEC_DIR} ${PIPELINE_ENV_PROTO}
    DEPENDS ${PIPELINE_ENV_PROTO}
    COMMENT "Generating the pipeline environment's types"
)
add_custom_command(
    OUTPUT ${PIPELINE_ENV_INC}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/embedded
    COMMAND ${CMAKE_COMMAND} -DIN=${PIPELINE_ENV_YAML} -DOUT=${PIPELINE_ENV_INC} -DTAG=VPIPELINE
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_text.cmake
    DEPENDS ${PIPELINE_ENV_YAML} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_text.cmake
    COMMENT "Embedding the pipeline environment"
    VERBATIM
)
add_library(vurio_condition STATIC
    src/adjustments/condition.cpp
    ${PIPELINE_ENV_PB}
    ${PIPELINE_ENV_INC}
)
target_include_directories(vurio_condition
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${PROTO_BUILD_DIR} ${CMAKE_BINARY_DIR}/embedded)
target_link_libraries(vurio_condition PUBLIC vurio_cel)

# Optional ONNX Runtime (generic, cross-platform friendly)
# Allow user to provide ONNXRUNTIME_ROOT (var or env) or rely on common prefixes
if(NOT ONNXRUNTIME_ROOT AND DEFINED ENV{ONNXRUNTIME_ROOT})
    set(ONNXRUNTIME_ROOT $ENV{ONNXRUNTIME_ROOT})
endif()

set(_onnx_hints
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/include
    ${ONNXRUNTIME_ROOT}/include
    ${ONNXRUNTIME_ROOT}
    /opt/homebrew/include
    /usr/local/include
    /usr/include
    ${CMAKE_PREFIX_PATH}
)
set(_onnx_lib_hints
    ${ONNXRUNTIME_ROOT}/lib
    ${ONNXRUNTIME_ROOT}
    /opt/homebrew/lib
    /usr/local/lib
    /usr/lib
    ${CMAKE_PREFIX_PATH}
)

find_path(ONNXRUNTIME_INCLUDE_DIR onnxruntime/core/session/onnxruntime_cxx_api.h
    HINTS ${_onnx_hints}
    PATH_SUFFIXES include)
find_library(ONNXRUNTIME_LIBRARY NAMES onnxruntime onnxruntime.1 libonnxruntime
    HINTS ${_onnx_lib_hints})

# Fallback manual detection on Apple/Homebrew if not found
if(NOT ONNXRUNTIME_INCLUDE_DIR)
    foreach(prefix /opt/homebrew /usr/local /usr)
        if(EXISTS "${prefix}/include/onnxruntime/core/session/onnxruntime_cxx_api.h")
            set(ONNXRUNTIME_INCLUDE_DIR "${prefix}/include")
            break()
        endif()
    endforeach()
endif()
if(NOT ONNXRUNTIME_LIBRARY)
    foreach(prefix /opt/homebrew /usr/local /usr)
        if(EXISTS "${prefix}/lib/libonnxruntime.dylib")
            set(ONNXRUNTIME_LIBRARY "${prefix}/lib/libonnxruntime.dylib")
            break()
        elseif(EXISTS "${prefix}/lib/libonnxruntime.so")
            set(ONNXRUNTIME_LIBRARY "${prefix}/lib/libonnxruntime.so")
            break()
        endif()
    endforeach()
endif()
# ONNX Runtime headers are vendored locally in third_party / provided locally by hints.
if(ONNXRUNTIME_INCLUDE_DIR AND ONNXRUNTIME_LIBRARY)
    message(STATUS "ONNX Runtime found: ${ONNXRUNTIME_LIBRARY}")
    include_directories(${ONNXRUNTIME_INCLUDE_DIR})
    add_definitions(-DHAVE_ONNXRUNTIME)
    
    # Model download: run only when models/clip-image-vitb32.onnx is missing (no re-download if it exists)
    file(MAKE_DIRECTORY ${CMAKE_SOURCE_DIR}/models)
    set(CLIP_VITB32_MODEL "${CMAKE_SOURCE_DIR}/models/clip-image-vitb32.onnx")
    add_custom_command(
        OUTPUT ${CLIP_VITB32_MODEL}
        COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_SOURCE_DIR}
            ${CMAKE_SOURCE_DIR}/scripts/download_placeholder_models.sh
        COMMENT "Ensuring ONNX models exist (download or placeholder; skipped if model already present)"
        VERBATIM
    )
    add_custom_target(download_models DEPENDS ${CLIP_VITB32_MODEL})
    message(STATUS "ONNX models will be downloaded automatically during build (only when missing)")
else()
    message(STATUS "ONNX Runtime not found - QUALITY pipeline will remain stubbed")
endif()

# Include directories
include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}    # VER-1: for "generated/version_info.hpp"
    ${CMAKE_BINARY_DIR}/embedded   # "builtin_recipes.inc" (starter recipes)
    ${ImageMagick++_INCLUDE_DIRS}
)

# Link directories
link_directories(${ImageMagick++_LIBRARY_DIRS})

# Add subdirectories
add_subdirectory(src)
add_subdirectory(tests)
# Note: examples are now in tests/examples and built via tests/CMakeLists.txt

# Create unified config library
add_library(unified_config_lib STATIC
    src/config/unified_observable_config.cpp
    src/config/config_property_manager.cpp
    src/config/config_property.cpp
    src/config/config_yaml_serializer.cpp
    src/config/config_file_manager.cpp
    src/config/config_file_monitor.cpp
    src/config/config_event_manager.cpp
    src/config/config_change_event.cpp
    src/config/config_validator.cpp
    src/config/config_type_converter.cpp
    src/config/config_manager_factory.cpp
)

target_include_directories(unified_config_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(unified_config_lib
    yaml-cpp::yaml-cpp
)

# Main executable
add_executable(media_dedup_server
    src/main.cpp
    src/core/server.cpp
    src/core/server_logging_setup.cpp
    src/core/server_instance_checker.cpp
    src/core/server_config_manager.cpp
    src/core/server_server_initializer.cpp
    src/core/server_server_shutdown.cpp
    src/services/eject_service.cpp
    src/orchestration/integrity_check_service.cpp
    src/database/database_service.cpp
    src/database/session/session_manager.cpp
    src/database/user_settings/user_settings_ops.cpp
    src/catalogue/catalogue.cpp
    src/catalogue/catalogue_manager.cpp
    src/catalogue/importer.cpp
    src/database/catalogues_ops.cpp
    src/database/scanned_files/scanned_files_ops.cpp
    src/database/processing_errors_ops.cpp
    src/utils/thumbnail_generator.cpp
    src/adjustments/tools/rotate_tool.cpp
    src/adjustments/tools/crop_tool.cpp
    src/adjustments/tools/param_tool.cpp
    src/adjustments/tools/layer_tools.cpp
    src/adjustments/tools/perspective_tool.cpp
    src/adjustments/tools/tone_tools.cpp
    src/adjustments/tools/detail_tools.cpp
    src/adjustments/tools/local_tone_tools.cpp
    src/adjustments/tools/lens_tool.cpp
    src/adjustments/lens_profiles.cpp
    src/adjustments/tool_help.cpp
    src/adjustments/tools/look_tools.cpp
    src/adjustments/blend.cpp
    src/adjustments/drivers.cpp
    src/adjustments/scene_signals.cpp
    src/adjustments/lut3d.cpp
    src/adjustments/picture_facts.cpp
    src/adjustments/auto_enhance.cpp
    src/adjustments/conditions.cpp
    src/adjustments/pipeline_graph.cpp
    src/adjustments/pipeline_requirements.cpp
    src/adjustments/pipeline_schema.cpp
    src/adjustments/masks.cpp
    src/adjustments/mask_detectors.cpp
    src/adjustments/export_models.cpp
    src/adjustments/mask_service.cpp
    src/adjustments/tool_registry.cpp
    src/adjustments/render_plan.cpp
    src/adjustments/compiled_ops.cpp
    src/adjustments/chain_engine.cpp
    src/adjustments/preview_session.cpp
    src/adjustments/adjustment_document.cpp
    src/adjustments/sidecar_layout.cpp
    src/adjustments/sidecar_store.cpp
    src/adjustments/adjustment_store.cpp
    src/adjustments/recipe_store.cpp
    src/adjustments/recipe_calls.cpp
    src/adjustments/export_renderer.cpp
    src/database/adjustments_ops.cpp
    src/database/recipes_ops.cpp
    src/utils/orphan_sweeper.cpp
    src/utils/subprocess_runner.cpp
    src/utils/temp_paths.cpp
    src/utils/tool_paths.cpp
    src/core/media_ready_bus.cpp
    src/core/media_generation_failures.cpp
    src/core/media_backfill.cpp
    src/core/media_backfill_hook.cpp
    src/core/place_resolver.cpp
    src/database/faces_ops.cpp
    src/database/places_ops.cpp
    src/media_processors/face/face_align.cpp
    src/media_processors/face/face_clusterer.cpp
    src/media_processors/face/face_scan_service.cpp
    src/orchestration/thread_pool_manager.cpp
    src/orchestration/scheduler_service.cpp
    src/orchestration/files_manager.cpp
    src/orchestration/duplicate_finder.cpp
    src/filesmanager/file_scanner.cpp
    src/filesmanager/files_service.cpp
    src/filesmanager/media_availability.cpp
    src/filesmanager/disk_cache.cpp
    include/database/user_settings_service.hpp
    src/core/server_console_input_manager.cpp
    src/database/database_manager.cpp
    src/media_processors/media_processor.cpp
    src/media_processors/image_processor.cpp
    src/media_processors/image/pipeline_thumbnail_helper.cpp
    src/media_processors/thumbnail_service.cpp
    src/media_processors/image/backends/image_magick_adapter.cpp
    src/media_processors/image/backends/image_magick_transcoder.cpp
    src/media_processors/image/backends/raw_file_detector.cpp
    src/media_processors/image/backends/raw_demosaic_renderer.cpp
    src/media_processors/image/backends/raw_embedded_extractor.cpp
    src/media_processors/image/backends/exif_reader.cpp
    src/media_processors/image/backends/heic_adapter.cpp
    src/media_processors/image/backends/tiff_validator.cpp
    src/media_processors/image/backends/transcoding_pipeline.cpp
    src/media_processors/image/pipelines/quality_pipeline.cpp
    src/media_processors/image/backends/onnx_adapter.cpp
    src/media_processors/image/backends/onnx_session_manager.cpp
    src/media_processors/text/clip_tokenizer.cpp
    src/search/text_search_engine.cpp
    src/search/location_geocoder.cpp
    src/search/offline_reverse_geocoder.cpp
    src/search/exif_query_parser.cpp
    src/search/exif_keyword_config.cpp
    src/search/llm_runtime.cpp
    src/search/query_fact_schema.cpp
    src/search/llm_query_structurer.cpp
    src/search/llm_fact_validator.cpp
    src/search/relative_date_resolver.cpp
    src/search/setting_detector.cpp
    src/database/image_artifacts_ops.cpp
    src/database/vector_index.cpp
    src/database/duplicate_groups_ops.cpp
    src/database/day_groups_ops.cpp
    src/database/thumbnail_cache_ops.cpp
    src/database/preview_cache_ops.cpp
    src/database/ejected_files_ops.cpp
    src/database/audit_ops.cpp
    src/media_processors/similarity/similarity_calculator.cpp
    src/core/grpc_server/grpc_server_core.cpp
    src/core/broker/instance_broker.cpp
    ${PROTO_BUILD_DIR}/dedup.pb.cc
    ${PROTO_BUILD_DIR}/dedup.grpc.pb.cc
    ${PROTO_BUILD_DIR}/broker.pb.cc
    ${PROTO_BUILD_DIR}/broker.grpc.pb.cc
)

# Add model download dependency if ONNX Runtime is available
# Run download_models when building the server so models/ exists and is populated (real or placeholder)
if(ONNXRUNTIME_INCLUDE_DIR AND ONNXRUNTIME_LIBRARY)
    add_dependencies(media_dedup_server download_models)
endif()

# VER-1: refresh the version embeddings before compiling anything that
# includes generated/version_info.hpp. all_unit_tests is defined in
# tests/CMakeLists.txt; CMake targets are global, so wiring it here works.
add_dependencies(media_dedup_server gen_version_info)
add_dependencies(all_unit_tests gen_version_info)

# Everything that compiles recipe_store.cpp needs the embedded starters first.
add_dependencies(media_dedup_server gen_builtin_recipes)
add_dependencies(all_unit_tests gen_builtin_recipes)

# FACE-1: the Vision face detector is Objective-C++ and Apple-only. The
# rest of the face pipeline is portable C++ behind the FaceDetector seam.
if(APPLE)
    # Compiled as CXX with -x objective-c++ so no enable_language(OBJCXX)
    # is needed (enabling it mid-project breaks the llama.cpp subproject's
    # implicit link directories).
    target_sources(media_dedup_server PRIVATE src/media_processors/face/vision_face_detector.mm)
    set_source_files_properties(src/media_processors/face/vision_face_detector.mm
        PROPERTIES LANGUAGE CXX COMPILE_FLAGS "-x objective-c++ -fobjc-arc")
    # CHAIN-5: Vision subject lifting behind the `subject` mask source,
    # registered by its own static initializer (server target only).
    target_sources(media_dedup_server PRIVATE src/adjustments/vision_subject_mask.mm)
    set_source_files_properties(src/adjustments/vision_subject_mask.mm
        PROPERTIES LANGUAGE CXX COMPILE_FLAGS "-x objective-c++ -fobjc-arc")
    target_link_libraries(media_dedup_server
        "-framework Vision" "-framework ImageIO" "-framework CoreGraphics" "-framework CoreVideo" "-framework Foundation")
endif()

# Link libraries
target_link_libraries(media_dedup_server
    vurio_condition
    Poco::Foundation
    Poco::Data
    Poco::DataSQLite
    Poco::Util
    Poco::Net
    Poco::JSON
    ${SQLITE3_LIBRARIES}
    unified_config_lib
    yaml-cpp::yaml-cpp
    ${GRPC_LIBRARIES}
    ${PROTOBUF_LIBRARIES}
    ${OpenCV_LIBS}
    ${ONNXRUNTIME_LIBRARY}
    ${ImageMagick++_LIBRARIES}
    ${LIBRAW_LIBRARIES}
    ${LIBTIFF_LIBRARIES}
    ${LIBEXIF_LIBRARIES}
    llama
)

# Add include directories and link directories for LibRaw, libtiff, and SQLite
target_include_directories(media_dedup_server PRIVATE
    ${LIBRAW_INCLUDE_DIRS}
    ${LIBTIFF_INCLUDE_DIRS}
    ${LIBEXIF_INCLUDE_DIRS}
    ${SQLITE3_INCLUDE_DIRS}
    ${GRPC_INCLUDE_DIRS}
    ${PROTOBUF_INCLUDE_DIRS}
)
target_link_directories(media_dedup_server PRIVATE
    ${LIBRAW_LIBRARY_DIRS}
    ${LIBTIFF_LIBRARY_DIRS}
    ${LIBEXIF_LIBRARY_DIRS}
    ${GRPC_LIBRARY_DIRS}
    ${PROTOBUF_LIBRARY_DIRS}
)

# Set compile definitions (SQLITE_ENABLE_LOAD_EXTENSION for vector_index / sqlite-vec)
target_compile_definitions(media_dedup_server PRIVATE
    SQLITE_ENABLE_LOAD_EXTENSION
    ${SQLITE3_CFLAGS_OTHER}
)


# Install rules
install(TARGETS media_dedup_server
    RUNTIME DESTINATION bin
    LIBRARY DESTINATION lib
    ARCHIVE DESTINATION lib
)

# Install configuration files
install(FILES config/config.yaml
    DESTINATION etc/media_dedup_server
)

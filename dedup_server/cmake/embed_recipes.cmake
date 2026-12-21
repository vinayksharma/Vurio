# Turns assets/recipes/*.json into a C++ include: one {file name, file text}
# initializer per file, in file-name order. Run by the build whenever a file
# in that folder changes (see gen_builtin_recipes in CMakeLists.txt).
#
#   cmake -DRECIPES_DIR=<folder> -DOUT=<builtin_recipes.inc> -P embed_recipes.cmake
#
# Each file is a Vurio pipeline file (SPEC-1), the same format the app exports. A file
# that is not valid JSON, or not that format, fails the build here rather
# than at server start.
file(GLOB recipe_files "${RECIPES_DIR}/*.json")
list(SORT recipe_files)
if(NOT recipe_files)
    message(FATAL_ERROR "No starter recipes found in ${RECIPES_DIR}")
endif()

set(text "// Generated from assets/recipes/*.json by cmake/embed_recipes.cmake. Do not edit.\n")
foreach(recipe_file IN LISTS recipe_files)
    get_filename_component(file_name "${recipe_file}" NAME)
    file(READ "${recipe_file}" body)
    string(JSON format ERROR_VARIABLE json_error GET "${body}" format)
    if(json_error)
        message(FATAL_ERROR "assets/recipes/${file_name}: ${json_error}")
    endif()
    if(format STREQUAL "vurio-pipeline")
        set(list_key pipelines)
    elseif(format STREQUAL "vurio-recipes")
        set(list_key recipes)
    else()
        message(FATAL_ERROR "assets/recipes/${file_name}: not a Vurio pipeline or recipes file (format is '${format}')")
    endif()
    string(JSON recipe_count ERROR_VARIABLE json_error LENGTH "${body}" ${list_key})
    if(json_error OR recipe_count EQUAL 0)
        message(FATAL_ERROR "assets/recipes/${file_name}: holds no recipes")
    endif()
    string(FIND "${body}" ")VRECIPE\"" clash)
    if(NOT clash EQUAL -1)
        message(FATAL_ERROR "assets/recipes/${file_name}: contains the raw-string terminator )VRECIPE\"")
    endif()
    string(APPEND text "{\"${file_name}\", R\"VRECIPE(${body})VRECIPE\"},\n")
endforeach()
file(WRITE "${OUT}" "${text}")

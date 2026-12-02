cmake_minimum_required(VERSION 3.16)
project(emberfall_retrom_wasm LANGUAGES C CXX)

set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(EMBERFALL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

# Add upstream libraries with EXCLUDE_FROM_ALL so only targets linked by systemnnn_wasm are built.
add_subdirectory("${EMBERFALL_ROOT}/core" "${CMAKE_CURRENT_BINARY_DIR}/nnn-core" EXCLUDE_FROM_ALL)
add_subdirectory("${EMBERFALL_ROOT}/platform/render" "${CMAKE_CURRENT_BINARY_DIR}/nnn-render" EXCLUDE_FROM_ALL)
add_subdirectory("${EMBERFALL_ROOT}/platform/scene" "${CMAKE_CURRENT_BINARY_DIR}/nnn-scene" EXCLUDE_FROM_ALL)

# Enable native WASM exception handling across all compiled targets for clean C++17 exception semantics.
set(EMBERFALL_WASM_COMPILE_FLAGS
    -fwasm-exceptions
    "-ffile-prefix-map=${EMBERFALL_ROOT}=/src"
    "-fdebug-prefix-map=${EMBERFALL_ROOT}=/src"
    "-ffile-prefix-map=${CMAKE_CURRENT_BINARY_DIR}=/build"
    "-fdebug-prefix-map=${CMAKE_CURRENT_BINARY_DIR}=/build"
)

foreach(tgt IN ITEMS
    nnn-script-core
    nnn-game-audio
    nnn-image-core
    nnn-archive-core
    nnn-png-core
    nnn-dwq-core
    emberfall-render
    emberfall-scene
    zlibstatic
    png_static
)
    if(TARGET ${tgt})
        target_compile_options(${tgt} PRIVATE ${EMBERFALL_WASM_COMPILE_FLAGS})
    endif()
endforeach()

add_executable(systemnnn_wasm emberfall_wasm.cpp)
target_link_libraries(systemnnn_wasm PRIVATE emberfall-scene)
target_compile_options(systemnnn_wasm PRIVATE
    -Wall -Wextra -Wpedantic
    ${EMBERFALL_WASM_COMPILE_FLAGS}
)

set_target_properties(systemnnn_wasm PROPERTIES
    SUFFIX ".mjs"
    OUTPUT_NAME "systemnnn_wasm"
)

target_link_options(systemnnn_wasm PRIVATE
    -fwasm-exceptions
    -sMODULARIZE=1
    -sEXPORT_ES6=1
    -sENVIRONMENT=web,worker,node
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=33554432
    -sMAXIMUM_MEMORY=1073741824
    -sSTACK_SIZE=2097152
    -sFORCE_FILESYSTEM=1
    -sEXIT_RUNTIME=0
    -sASSERTIONS=0
    -sFILESYSTEM=1
    -sDEFAULT_LIBRARY_FUNCS_TO_INCLUDE=$stringToUTF8,$UTF8ToString,$lengthBytesUTF8
    -sEXPORTED_FUNCTIONS=_malloc,_free
    "-sEXPORTED_RUNTIME_METHODS=['FS','HEAPU8','HEAPU32','HEAP32','HEAPF32','UTF8ToString','stringToUTF8','lengthBytesUTF8']"
)

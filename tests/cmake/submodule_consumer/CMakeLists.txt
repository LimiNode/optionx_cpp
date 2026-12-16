cmake_minimum_required(VERSION 3.18)
project(optionx_submodule_consumer LANGUAGES CXX)

option(OPTIONX_BUILD_DEPS "Build the bundled dependencies for this consumer" ON)
set(OPTIONX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(OPTIONX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)

add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../.." optionx_build)

add_executable(optionx_submodule_consumer main.cc)
target_link_libraries(
    optionx_submodule_consumer
    PRIVATE
    optionx_cpp::optionx_cpp
)

if(WIN32)
    if(OPTIONX_BUILD_DEPS)
        set(runtime_dir "${CMAKE_CURRENT_BINARY_DIR}/optionx_build/bin")
    else()
        set(runtime_dir "${OPTIONX_DEPS_BUILD_DIR}/bin")
    endif()
    add_custom_command(TARGET optionx_submodule_consumer POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            "-DOPTIONX_RUNTIME_DLL_DIR=${runtime_dir}"
            "-DOPTIONX_RUNTIME_TARGET_DIR=$<TARGET_FILE_DIR:optionx_submodule_consumer>"
            -P "${CMAKE_CURRENT_LIST_DIR}/../../../cmake/copy_runtime_dlls.cmake"
        VERBATIM
    )
endif()

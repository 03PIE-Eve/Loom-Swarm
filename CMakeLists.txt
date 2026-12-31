cmake_minimum_required(VERSION 3.21)
project(LoomSwarm VERSION 0.3.0 LANGUAGES CXX)

find_package(libpqxx 7.8...<8 CONFIG QUIET)
if(TARGET libpqxx::pqxx)
    set(swarm_client libpqxx::pqxx)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(PQXX REQUIRED IMPORTED_TARGET "libpqxx>=7.8" "libpqxx<8")
    set(swarm_client PkgConfig::PQXX)
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/schema.sql)
file(READ src/schema.sql SWARM_SCHEMA)
configure_file(src/schema.hpp.in generated/schema.hpp @ONLY)

add_library(loom_swarm STATIC
    src/store.cpp src/runtime.cpp src/observation.cpp src/scheduler.cpp src/actions.cpp src/dispatch.cpp)
add_library(LoomSwarm::Runtime ALIAS loom_swarm)
target_compile_features(loom_swarm PUBLIC cxx_std_17)
target_include_directories(loom_swarm PUBLIC include PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(loom_swarm PRIVATE ${swarm_client})

add_executable(swarm-lab app/main.cpp)
target_link_libraries(swarm-lab PRIVATE LoomSwarm::Runtime)
include(CTest)
set(swarm_targets loom_swarm swarm-lab)
if(BUILD_TESTING)
    add_executable(swarm-action-fixture tests/action_client.cpp)
    target_link_libraries(swarm-action-fixture PRIVATE LoomSwarm::Runtime ${swarm_client})
    list(APPEND swarm_targets swarm-action-fixture)
endif()

foreach(target IN LISTS swarm_targets)
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /W4 /permissive-)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

if(BUILD_TESTING)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    foreach(suite roundtrip observation scheduler actions recovery)
        add_test(NAME swarm.${suite}
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/${suite}.py"
                    "$<TARGET_FILE:swarm-lab>" "${CMAKE_CURRENT_BINARY_DIR}/evidence"
                    "$<TARGET_FILE:swarm-action-fixture>")
        set_tests_properties(swarm.${suite} PROPERTIES TIMEOUT 180)
    endforeach()
endif()

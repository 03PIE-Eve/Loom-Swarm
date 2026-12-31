cmake_minimum_required(VERSION 3.21)
project(LoomSwarm VERSION 0.4.0 LANGUAGES CXX)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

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
set_target_properties(loom_swarm PROPERTIES EXPORT_NAME Runtime)
target_include_directories(loom_swarm PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
    PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(loom_swarm PRIVATE ${swarm_client})

add_executable(swarm-lab app/main.cpp)
target_link_libraries(swarm-lab PRIVATE LoomSwarm::Runtime)
include(CTest)
set(swarm_targets loom_swarm swarm-lab)
option(LOOM_SWARM_STUDIES "Build the deterministic research runner" ON)
if(LOOM_SWARM_STUDIES)
    find_package(nlohmann_json 3.11 CONFIG REQUIRED)
    find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto)
    add_library(loom_swarm_study STATIC src/strategy.cpp src/experiment.cpp src/live.cpp src/replay.cpp)
    add_library(LoomSwarm::Study ALIAS loom_swarm_study)
    set_target_properties(loom_swarm_study PROPERTIES EXPORT_NAME Study)
    target_link_libraries(loom_swarm_study PUBLIC LoomSwarm::Runtime
        PRIVATE "$<BUILD_INTERFACE:nlohmann_json::nlohmann_json>" OpenSSL::Crypto)
    add_executable(swarm-study app/study.cpp)
    target_link_libraries(swarm-study PRIVATE LoomSwarm::Study)
    add_executable(swarm-replay app/replay.cpp)
    target_link_libraries(swarm-replay PRIVATE LoomSwarm::Study)
    list(APPEND swarm_targets loom_swarm_study swarm-study swarm-replay)
endif()

set(package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/LoomSwarm")
install(TARGETS ${swarm_targets} EXPORT LoomSwarmTargets)
install(FILES include/loom/swarm/runtime.hpp include/loom/swarm/actions.hpp
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/loom/swarm")
if(LOOM_SWARM_STUDIES)
    install(FILES include/loom/swarm/strategy.hpp include/loom/swarm/study.hpp
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/loom/swarm")
    install(FILES experiments/documents.json DESTINATION "${CMAKE_INSTALL_DATADIR}/LoomSwarm")
endif()
install(EXPORT LoomSwarmTargets NAMESPACE LoomSwarm:: DESTINATION "${package_dir}")
configure_package_config_file(cmake/LoomSwarmConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/LoomSwarmConfig.cmake" INSTALL_DESTINATION "${package_dir}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/LoomSwarmConfigVersion.cmake"
    COMPATIBILITY SameMinorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/LoomSwarmConfig.cmake"
              "${CMAKE_CURRENT_BINARY_DIR}/LoomSwarmConfigVersion.cmake"
        DESTINATION "${package_dir}")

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
    if(LOOM_SWARM_STUDIES)
        add_test(NAME swarm.study
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/study.py"
                    "$<TARGET_FILE:swarm-lab>" "${CMAKE_CURRENT_BINARY_DIR}/evidence"
                    "$<TARGET_FILE:swarm-study>" "${CMAKE_CURRENT_SOURCE_DIR}/experiments/documents.json")
        add_test(NAME swarm.consumer
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer.py"
                    "$<TARGET_FILE:swarm-lab>" "${CMAKE_CURRENT_BINARY_DIR}/evidence"
                    "${CMAKE_COMMAND}" "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_GENERATOR}"
                    "${CMAKE_CXX_FLAGS}" "${CMAKE_EXE_LINKER_FLAGS}" "${CMAKE_CXX_COMPILER}")
        add_test(NAME swarm.replay
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay.py"
                    "$<TARGET_FILE:swarm-lab>" "${CMAKE_CURRENT_BINARY_DIR}/evidence"
                    "$<TARGET_FILE:swarm-replay>" "${CMAKE_CURRENT_SOURCE_DIR}/experiments/documents.json")
        set_tests_properties(swarm.study PROPERTIES FIXTURES_SETUP study_records)
        set_tests_properties(swarm.replay PROPERTIES FIXTURES_REQUIRED study_records)
        set_tests_properties(swarm.study swarm.consumer swarm.replay PROPERTIES TIMEOUT 120)
    endif()
endif()

# VISE runtime texture-add plugin (vise-textures.asi)
#
# Loads .dgtex texture files from <runner>/mods/textures and serves added/replaced
# texture pool records and pixels through the game's DirectStorage queue.
# Windows-only (GTA VI 1.0.2.1 DirectStorage layout). Unit tests are portable.

if(WIN32)
    add_library(vise_textures_asi SHARED
        src/plugin_entry.cpp
        src/dgtex.cpp
        src/planner.cpp
        src/pool_io.cpp
        src/runner_files.cpp
        src/runtime.cpp
    )

    set_target_properties(vise_textures_asi PROPERTIES
        PREFIX ""
        OUTPUT_NAME "vise-textures"
        SUFFIX ".asi"
    )
    vise_attach_win32_version(vise_textures_asi DESCRIPTION "VISE texture plugin")

    target_include_directories(vise_textures_asi PRIVATE
        "${PROJECT_SOURCE_DIR}/core/include"
    )
    target_link_libraries(vise_textures_asi PRIVATE vise::sdk)
    target_compile_definitions(vise_textures_asi PRIVATE
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )
    target_compile_features(vise_textures_asi PRIVATE cxx_std_20)

    if(MSVC)
        set_property(TARGET vise_textures_asi PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(vise_textures_asi PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(vise_textures_asi PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()

    add_custom_target(vise_textures DEPENDS vise_textures_asi)
endif()

if(BUILD_TESTING)
    if(WIN32)
        add_executable(vise_textures_standby_tests
            tests/standby_tests.cpp src/runtime.cpp src/runner_files.cpp src/dgtex.cpp src/planner.cpp src/pool_io.cpp)
        target_include_directories(vise_textures_standby_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${PROJECT_SOURCE_DIR}/core/include"
        )
        target_compile_features(vise_textures_standby_tests PRIVATE cxx_std_20)
        if(MSVC)
            target_compile_options(vise_textures_standby_tests PRIVATE /W4 /WX /permissive- /utf-8)
        else()
            target_compile_options(vise_textures_standby_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()
        add_test(NAME vise.offline.textures_standby COMMAND vise_textures_standby_tests
            "${CMAKE_CURRENT_BINARY_DIR}/standby-fixture")
        set_tests_properties(vise.offline.textures_standby PROPERTIES TIMEOUT 10)

        add_executable(vise_textures_runtime_regression_tests
            tests/runtime_regression_tests.cpp src/runtime.cpp src/runner_files.cpp src/dgtex.cpp src/planner.cpp src/pool_io.cpp)
        target_include_directories(vise_textures_runtime_regression_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${PROJECT_SOURCE_DIR}/core/include"
        )
        target_compile_features(vise_textures_runtime_regression_tests PRIVATE cxx_std_20)
        if(MSVC)
            target_compile_options(vise_textures_runtime_regression_tests PRIVATE /W4 /WX /permissive- /utf-8)
        else()
            target_compile_options(vise_textures_runtime_regression_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()
        add_test(NAME vise.offline.textures_runtime_regression COMMAND vise_textures_runtime_regression_tests
            "${CMAKE_CURRENT_BINARY_DIR}/runtime-regression-fixture")
        set_tests_properties(vise.offline.textures_runtime_regression PROPERTIES TIMEOUT 15)
        add_test(NAME vise.offline.textures_readonly_iat COMMAND vise_textures_runtime_regression_tests
            "${CMAKE_CURRENT_BINARY_DIR}/runtime-regression-fixture" "--readonly-iat")
        set_tests_properties(vise.offline.textures_readonly_iat PROPERTIES TIMEOUT 15)

        # Stands in for the module of a runner that reads the pools with file code of its own.
        add_library(vise_textures_fake_runner SHARED tests/fake_file_runner.cpp)
        target_compile_features(vise_textures_fake_runner PRIVATE cxx_std_20)
        set_target_properties(vise_textures_fake_runner PROPERTIES
            PREFIX ""
            OUTPUT_NAME "hustler_game"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fake-runner"
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fake-runner"
            ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fake-runner"
            PDB_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fake-runner"
        )
        if(MSVC)
            target_compile_options(vise_textures_fake_runner PRIVATE /W4 /WX /permissive- /utf-8)
        else()
            target_compile_options(vise_textures_fake_runner PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()

        # The same module under the name that Tequila's native version has.
        add_custom_command(TARGET vise_textures_fake_runner POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/fake-tequila"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different $<TARGET_FILE:vise_textures_fake_runner>
                "${CMAKE_CURRENT_BINARY_DIR}/fake-tequila/tequila_native.dll")

        add_executable(vise_textures_runner_files_tests
            tests/runner_files_tests.cpp src/runtime.cpp src/runner_files.cpp src/dgtex.cpp src/planner.cpp src/pool_io.cpp)
        target_include_directories(vise_textures_runner_files_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${PROJECT_SOURCE_DIR}/core/include"
        )
        add_dependencies(vise_textures_runner_files_tests vise_textures_fake_runner)
        target_compile_features(vise_textures_runner_files_tests PRIVATE cxx_std_20)
        if(MSVC)
            target_compile_options(vise_textures_runner_files_tests PRIVATE /W4 /WX /permissive- /utf-8)
        else()
            target_compile_options(vise_textures_runner_files_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()
        add_test(NAME vise.offline.textures_runner_files COMMAND vise_textures_runner_files_tests
            "${CMAKE_CURRENT_BINARY_DIR}/runner-files-fixture"
            $<TARGET_FILE:vise_textures_fake_runner>)
        set_tests_properties(vise.offline.textures_runner_files PROPERTIES TIMEOUT 15)
        add_custom_command(TARGET vise_textures_runner_files_tests POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:vise_textures_fake_runner>" "${CMAKE_CURRENT_BINARY_DIR}/bloody.dll")
        add_test(NAME vise.offline.textures_runner_files_bloody COMMAND vise_textures_runner_files_tests
            "${CMAKE_CURRENT_BINARY_DIR}/bloody-test" "${CMAKE_CURRENT_BINARY_DIR}/bloody.dll")
        add_test(NAME vise.offline.textures_runner_files_tequila COMMAND vise_textures_runner_files_tests
            "${CMAKE_CURRENT_BINARY_DIR}/runner-files-fixture"
            "${CMAKE_CURRENT_BINARY_DIR}/fake-tequila/tequila_native.dll")
        set_tests_properties(vise.offline.textures_runner_files_tequila PROPERTIES TIMEOUT 15)
        foreach(runner_dll IN ITEMS darner_native suspect_native vesper_engine)
            add_custom_command(TARGET vise_textures_fake_runner POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/fake-${runner_dll}"
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different $<TARGET_FILE:vise_textures_fake_runner>
                    "${CMAKE_CURRENT_BINARY_DIR}/fake-${runner_dll}/${runner_dll}.dll")
            add_test(NAME vise.offline.textures_runner_files_${runner_dll} COMMAND vise_textures_runner_files_tests
                "${CMAKE_CURRENT_BINARY_DIR}/runner-files-fixture"
                "${CMAKE_CURRENT_BINARY_DIR}/fake-${runner_dll}/${runner_dll}.dll")
            set_tests_properties(vise.offline.textures_runner_files_${runner_dll} PROPERTIES TIMEOUT 15)
        endforeach()

        add_executable(vise_textures_native_bridge_tests tests/native_bridge_tests.cpp
            src/native_file_bridge.cpp src/runner_files.cpp)
        target_include_directories(vise_textures_native_bridge_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
        target_compile_features(vise_textures_native_bridge_tests PRIVATE cxx_std_20)
        if(MSVC)
            target_compile_options(vise_textures_native_bridge_tests PRIVATE /W4 /WX /permissive- /utf-8)
        else()
            target_compile_options(vise_textures_native_bridge_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()
        add_dependencies(vise_textures_native_bridge_tests vise_textures_fake_runner)
        add_test(NAME vise.offline.textures_native_bridge COMMAND vise_textures_native_bridge_tests
            $<TARGET_FILE:vise_textures_fake_runner> "${CMAKE_CURRENT_BINARY_DIR}/native-bridge-fixture")
        set_tests_properties(vise.offline.textures_native_bridge PROPERTIES TIMEOUT 15)
    endif()
    add_executable(vise_textures_tests
        tests/texture_tests.cpp
        src/dgtex.cpp
        src/planner.cpp
        src/pool_io.cpp
    )
    target_include_directories(vise_textures_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(vise_textures_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(vise_textures_tests PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(vise_textures_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(
        NAME vise.offline.textures_unit
        COMMAND vise_textures_tests
    )

    if(WIN32 AND VISE_BUILD_HOSTS AND TARGET vise_offline_core)
        add_executable(vise_textures_offline_smoke
            tests/offline_smoke.cpp
        )
        target_link_libraries(vise_textures_offline_smoke PRIVATE vise::offline_core)
        target_compile_features(vise_textures_offline_smoke PRIVATE cxx_std_20)
        add_dependencies(vise_textures_offline_smoke vise_textures_asi)
        if(MSVC)
            target_compile_options(vise_textures_offline_smoke PRIVATE /W4 /WX /permissive- /utf-8)
        else()
            target_compile_options(vise_textures_offline_smoke PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()
        add_test(
            NAME vise.offline.textures_plugin_smoke
            COMMAND vise_textures_offline_smoke $<TARGET_FILE:vise_textures_asi>
        )
    endif()
endif()

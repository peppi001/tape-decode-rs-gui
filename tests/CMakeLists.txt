# Tests are added per milestone.
add_subdirectory(app)
add_subdirectory(audio)
add_subdirectory(stages)
add_subdirectory(export)

# Validate the custom decoder integration and profile round-trip without RF samples.
if(DEFINED Rust_CARGO_CACHED)
    set(_core_cargo "${Rust_CARGO_CACHED}")
else()
    find_program(_core_cargo cargo REQUIRED)
endif()
add_test(NAME custom_motor_rust COMMAND "${_core_cargo}" test --release --locked
    --manifest-path "${CMAKE_SOURCE_DIR}/rust/tdgui-core/Cargo.toml" --lib custom_motor_)
set(_core_test_env "CARGO_TARGET_DIR=${CMAKE_BINARY_DIR}/cargo-core-tests")
get_filename_component(_core_cargo_dir "${_core_cargo}" DIRECTORY)
if(EXISTS "${_core_cargo_dir}/rustc${CMAKE_EXECUTABLE_SUFFIX}")
    list(APPEND _core_test_env "RUSTC=${_core_cargo_dir}/rustc${CMAKE_EXECUTABLE_SUFFIX}")
endif()
if(TDGUI_RUST_TARGET_CPU)
    list(APPEND _core_test_env "RUSTFLAGS=-Ctarget-cpu=${TDGUI_RUST_TARGET_CPU}")
endif()
set_tests_properties(custom_motor_rust PROPERTIES ENVIRONMENT "${_core_test_env}" TIMEOUT 1800)

# Windows has no run path: put ONNX Runtime next to the test programs (a PATH entry
# would lose against the older onnxruntime.dll that Windows 11 has in System32).
if(WIN32 AND TDGUI_HAS_ONNXRUNTIME)
    foreach(_dir app audio stages export)
        configure_file("${TDGUI_ONNXRUNTIME_RUNTIME}"
                       "${CMAKE_CURRENT_BINARY_DIR}/${_dir}/${TDGUI_ONNXRUNTIME_RUNTIME_NAME}" COPYONLY)
    endforeach()
endif()

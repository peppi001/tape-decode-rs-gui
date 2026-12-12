find_package(Qt6 REQUIRED COMPONENTS Test)

function(tdgui_add_test name)
    qt_add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE tdgui-app Qt6::Test)
    add_test(NAME ${name} COMMAND ${name} ${ARGN})
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endfunction()

tdgui_add_test(test_alignmap)
tdgui_add_test(test_fieldindex)
tdgui_add_test(test_jobqueue -o "-,txt" -o "${CMAKE_BINARY_DIR}/test_jobqueue-results.txt,txt")
tdgui_add_test(test_chromarenderer -o "-,txt")
set_tests_properties(test_chromarenderer PROPERTIES TIMEOUT 180)
tdgui_add_test(test_settingspanel)
tdgui_add_test(test_profilecomparison)
tdgui_add_test(test_captureguess)
tdgui_add_test(test_hifi)
tdgui_add_test(test_uiperf)
tdgui_add_test(test_audiowaveform)
tdgui_add_test(test_previewengine)
tdgui_add_test(test_framestore)
set_tests_properties(test_previewengine PROPERTIES TIMEOUT 300)
set_tests_properties(test_hifi PROPERTIES TIMEOUT 300)

# Headless GUI self-test (plan §11): opens the sample slice, seeks, steps and
# checks the rendered picture. Skipped (77) without $TDGUI_SAMPLE_DIR.
add_test(NAME gui_selftest COMMAND tape-decode-gui --selftest)
set_tests_properties(gui_selftest PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    SKIP_RETURN_CODE 77
    TIMEOUT 300)
tdgui_add_test(test_updatecheck)

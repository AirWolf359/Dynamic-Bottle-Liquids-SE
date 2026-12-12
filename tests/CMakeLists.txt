function(dbl_test name)
    add_executable(${name} "${name}.cpp")
    target_include_directories(${name} PRIVATE "${PROJECT_SOURCE_DIR}")
    target_compile_definitions(${name} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

dbl_test(LiquidTextureAnimationTests)
dbl_test(LiquidTextureSloshTests)
dbl_test(FrameCostTests)
dbl_test(LiveLightSetTests)
dbl_test(LightReachTests)
target_link_libraries(LightReachTests PRIVATE d3d11)
dbl_test(ProfileLoadingTests)
target_link_libraries(ProfileLoadingTests PRIVATE nlohmann_json::nlohmann_json)

dbl_test(NativeGlassBindingTests)
target_link_libraries(NativeGlassBindingTests PRIVATE d3d11 d3dcompiler)
dbl_test(BottleProjectionTests)
target_link_libraries(BottleProjectionTests PRIVATE d3d11)
dbl_test(OpticalComposeTests)
target_link_libraries(OpticalComposeTests PRIVATE d3d11 d3dcompiler)

dbl_test(PointShadowAtlasTests)
target_link_libraries(PointShadowAtlasTests PRIVATE d3d11)

dbl_test(VROpenReceiverTests)
target_link_libraries(VROpenReceiverTests PRIVATE d3d11 d3dcompiler)
target_compile_definitions(VROpenReceiverTests PRIVATE DBL_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME OpenShadersOverlayTests
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/OpenShadersOverlayTests.py")
set(shader_output "${PROJECT_BINARY_DIR}/shaders")
add_test(NAME CompileProductionShaders
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/compile_shaders.py" --output "${shader_output}")
set_tests_properties(CompileProductionShaders PROPERTIES FIXTURES_SETUP ProductionShaders TIMEOUT 1200)
set_tests_properties(BottleProjectionTests OpticalComposeTests LightReachTests PROPERTIES
    FIXTURES_REQUIRED ProductionShaders WORKING_DIRECTORY "${shader_output}" TIMEOUT 60)

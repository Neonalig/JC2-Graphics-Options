cmake_minimum_required(VERSION 3.22)
project(GraphicsOptions VERSION 1.22.0 LANGUAGES C CXX)
if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "Build with MSVC for Win32.")
endif()
set(JC2_COMPOSITION_SDK "${CMAKE_CURRENT_SOURCE_DIR}/../Asset Composition/sdk" CACHE PATH "Asset Composition SDK")
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_CXX_STANDARD 17)
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/W4> $<$<COMPILE_LANGUAGE:CXX>:/WX> $<$<COMPILE_LANGUAGE:CXX>:/permissive->)
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX MOD_VERSION="${PROJECT_VERSION}")
# zlib's inflate, for the light bake.
add_library(GraphicsOptionsZlib STATIC third_party/zlib/adler32.c third_party/zlib/crc32.c third_party/zlib/inffast.c
    third_party/zlib/inflate.c third_party/zlib/inftrees.c third_party/zlib/zutil.c)
target_compile_options(GraphicsOptionsZlib PRIVATE /W0)
target_compile_definitions(GraphicsOptionsZlib PUBLIC Z_SOLO PRIVATE _CRT_SECURE_NO_WARNINGS)
add_library(${PROJECT_NAME} MODULE src/Plugin.cpp src/Device.cpp src/Scene.cpp src/World.cpp src/Wake.cpp src/Ocean.cpp src/Shaders.cpp src/WaterMap.cpp src/WaterTextures.cpp src/GpuTimer.cpp src/Lights.cpp)
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
# SMAA shader source and lookup textures, vendored in third_party/smaa.
set(smaa_header "${CMAKE_BINARY_DIR}/generated/SmaaData.h")
add_custom_command(OUTPUT "${smaa_header}"
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/Build-SmaaHeader.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/smaa" "${smaa_header}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/Build-SmaaHeader.py" "${CMAKE_CURRENT_SOURCE_DIR}/third_party/smaa/SMAA.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/smaa/AreaTex.tga" "${CMAKE_CURRENT_SOURCE_DIR}/third_party/smaa/SearchTex.tga"
    COMMENT "Generating the SMAA header")
add_custom_target(SmaaHeader DEPENDS "${smaa_header}")
include_directories("${CMAKE_BINARY_DIR}/generated")
add_dependencies(${PROJECT_NAME} SmaaHeader)
target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_BINARY_DIR}/generated")
include("${JC2_COMPOSITION_SDK}/JC2Logging.cmake")
set_target_properties(${PROJECT_NAME} PROPERTIES SUFFIX ".asi")
target_link_libraries(${PROJECT_NAME} PRIVATE d3d10 d3dcompiler delayimp GraphicsOptionsZlib)
# Load the D3D libraries only when a scene filter runs.
target_link_options(${PROJECT_NAME} PRIVATE /PDBALTPATH:%_PDB% /DELAYLOAD:d3d10.dll /DELAYLOAD:d3dcompiler_47.dll)
install(TARGETS ${PROJECT_NAME} LIBRARY DESTINATION .)
include("${JC2_COMPOSITION_SDK}/JC2Settings.cmake")
jc2_install_settings("${CMAKE_CURRENT_SOURCE_DIR}/jc2.graphics-options.jc2settings.json")
install(FILES LICENSE DESTINATION . RENAME ${PROJECT_NAME}-License.txt)
set(JC2_GAME_PATH "" CACHE PATH "Just Cause 2 folder for texture discovery. Empty finds it through Steam.")
# The Base water texture pack, generated from fixed seeds.
install(CODE "execute_process(COMMAND \"${Python3_EXECUTABLE}\" -B \"${CMAKE_CURRENT_SOURCE_DIR}/textures/Build-WaterTextures.py\"
    --pack \"\${CMAKE_INSTALL_PREFIX}/AssetComposition/GraphicsOptions/WaterTextures/Base\"
    --preview \"${CMAKE_BINARY_DIR}/WaterTextures/preview\" COMMAND_ERROR_IS_FATAL ANY)")
install(CODE "execute_process(COMMAND \"${Python3_EXECUTABLE}\" -B \"${CMAKE_CURRENT_SOURCE_DIR}/tools/Build-TextureMips.py\"
    --game \"${JC2_GAME_PATH}\" --stage \"\${CMAKE_INSTALL_PREFIX}\" COMMAND_ERROR_IS_FATAL ANY)")
include(CTest)
if(BUILD_TESTING)
    add_test(NAME QualityPresets COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/QualityPresets.py")
    add_executable(LightCache tests/LightCache.cpp)
    target_include_directories(LightCache PRIVATE "${JC2_COMPOSITION_SDK}")
    target_link_libraries(LightCache PRIVATE GraphicsOptionsZlib)
    add_test(NAME LightCache COMMAND LightCache)
    add_executable(ShaderCache tests/ShaderCache.cpp)
    target_include_directories(ShaderCache PRIVATE "${JC2_COMPOSITION_SDK}")
    target_link_libraries(ShaderCache PRIVATE d3dcompiler GraphicsOptionsZlib)
    add_test(NAME ShaderCache COMMAND ShaderCache)
    add_executable(Smoke tests/Smoke.cpp)
    target_include_directories(Smoke PRIVATE "${JC2_COMPOSITION_SDK}")
    target_link_libraries(Smoke PRIVATE d3d10 d3d10_1 d3dcompiler GraphicsOptionsZlib)
    add_dependencies(Smoke SmaaHeader)
    add_test(NAME Smoke COMMAND Smoke)
    add_executable(LiveShaders tests/LiveShaders.cpp)
    target_include_directories(LiveShaders PRIVATE "${JC2_COMPOSITION_SDK}")
    target_link_libraries(LiveShaders PRIVATE d3d10 d3d10_1 d3dcompiler GraphicsOptionsZlib)
    add_dependencies(LiveShaders SmaaHeader)
    add_test(NAME LiveShaders COMMAND LiveShaders)
    # The Base water texture pack, generated from fixed seeds.
    set(water_base "${CMAKE_BINARY_DIR}/WaterTextures/Base")
    add_custom_command(OUTPUT "${water_base}/pack.json"
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/textures/Build-WaterTextures.py" --pack "${water_base}"
            --preview "${CMAKE_BINARY_DIR}/WaterTextures/preview"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/textures/Build-WaterTextures.py" "${CMAKE_CURRENT_SOURCE_DIR}/textures/dds.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/textures/fields.py"
        COMMENT "Building the Base water textures")
    add_custom_target(WaterTexturesBase DEPENDS "${water_base}/pack.json")
    add_dependencies(Smoke WaterTexturesBase)
    target_compile_definitions(Smoke PRIVATE WATER_TEXTURES_BASE=L"${water_base}")
    # Shader parity reads the stock shaders and Showcase bakes the water map from the installed game.
    set(parity_game "${JC2_GAME_PATH}")
    if(NOT parity_game)
        execute_process(COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/Build-TextureMips.py" --print-game
            OUTPUT_VARIABLE parity_game OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    endif()
    file(TO_CMAKE_PATH "${parity_game}" parity_game)
    add_test(NAME DepthVariants COMMAND Smoke --depth "${parity_game}/JustCause2.exe")
    add_test(NAME ObjectMotion COMMAND Smoke --motion "${parity_game}/DX10_Shaders_F.shader_bundle")
    add_executable(Showcase tests/Showcase.cpp)
    add_dependencies(Showcase WaterTexturesBase)
    target_compile_definitions(Showcase PRIVATE WATER_TEXTURES_BASE=L"${water_base}" JC2_GAME=L"${parity_game}")
    target_include_directories(Showcase PRIVATE "${JC2_COMPOSITION_SDK}")
    target_link_libraries(Showcase PRIVATE d3d10 d3d10_1 d3dcompiler GraphicsOptionsZlib)
    add_dependencies(Showcase SmaaHeader)
    add_test(NAME Showcase COMMAND Showcase)
    # Every game offset GO reads, calls or patches holds what GameSites.h says it does.
    add_test(NAME GameSites COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/Inspect-Executable.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/Check-Sites.py")
    set_tests_properties(GameSites PROPERTIES ENVIRONMENT "JC2_GAME_PATH=${parity_game}")
    add_test(NAME TextureMips COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/Build-TextureMips.py" --self-test)
    add_executable(Parity tests/Parity.cpp)
    add_dependencies(Parity WaterTexturesBase)
    target_include_directories(Parity PRIVATE "${JC2_COMPOSITION_SDK}")
    target_compile_definitions(Parity PRIVATE WATER_TEXTURES_BASE=L"${water_base}")
    target_link_libraries(Parity PRIVATE d3d10 d3d10_1 d3dcompiler)
    add_dependencies(Parity SmaaHeader)
    add_test(NAME Parity COMMAND Parity "${parity_game}/DX10_Shaders_F.shader_bundle")
endif()

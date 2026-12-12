cmake_minimum_required(VERSION 3.24)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" FONIAS_VERSION LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS VERSION)
project(FoniasCaptureUtility VERSION "${FONIAS_VERSION}" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)

file(GLOB DIRECTSHOW_SOURCES CONFIGURE_DEPENDS third_party/directshow/*.cpp)
add_library(DirectShowBase STATIC ${DIRECTSHOW_SOURCES})
target_include_directories(DirectShowBase PUBLIC third_party/directshow)
target_compile_definitions(DirectShowBase PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(DirectShowBase PRIVATE /permissive /Zc:strictStrings- /wd4996)
target_link_libraries(DirectShowBase PUBLIC strmiids winmm ole32 oleaut32 uuid)

add_library(FoniasVideo STATIC src/video.cpp src/cameras.cpp src/localization.cpp)
target_include_directories(FoniasVideo PUBLIC src)
target_link_libraries(FoniasVideo PUBLIC advapi32 ole32)

add_library(FoniasVirtualCamera SHARED src/filter.cpp src/filter.def)
target_link_libraries(FoniasVirtualCamera PRIVATE FoniasVideo DirectShowBase)

add_library(FoniasCapture STATIC src/capture.cpp src/audio.cpp)
target_link_libraries(FoniasCapture PUBLIC FoniasVideo mfplat mf mfreadwrite mfuuid ole32 uuid)

add_executable(FoniasCaptureUtility WIN32 src/app.cpp src/setup_session.cpp src/update.cpp src/workspace_theme.cpp src/app.manifest src/branding.rc src/workspace.rc)
find_program(FXC_EXECUTABLE fxc HINTS
    "$ENV{WindowsSdkDir}/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64"
    "C:/Program Files (x86)/Windows Kits/10/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64"
    REQUIRED)
function(compile_preview_shader entry profile)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/${entry}.h")
    add_custom_command(OUTPUT "${header}"
        COMMAND "${FXC_EXECUTABLE}" /nologo /O3 /E "${entry}" /T "${profile}" /Fh "${header}" /Vn "${entry}"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/preview.hlsl"
        DEPENDS src/preview.hlsl VERBATIM)
    target_sources(FoniasCaptureUtility PRIVATE "${header}")
endfunction()
compile_preview_shader(PreviewVertex vs_4_0)
compile_preview_shader(PreviewPixel ps_4_0)
target_sources(FoniasCaptureUtility PRIVATE src/preview.cpp)
target_include_directories(FoniasCaptureUtility PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(FoniasCaptureUtility PRIVATE d3d11 dxgi)
target_compile_definitions(FoniasCaptureUtility PRIVATE FONIAS_VERSION=L"${PROJECT_VERSION}")
target_link_libraries(FoniasCaptureUtility PRIVATE FoniasCapture comctl32 shell32 gdi32 dwmapi msimg32 windowscodecs winhttp bcrypt runtimeobject)

add_executable(FoniasCameraSetup WIN32 src/setup.cpp src/branding.rc)
target_link_libraries(FoniasCameraSetup PRIVATE FoniasVideo shell32)

add_executable(FoniasUpdate WIN32 src/update_launcher.cpp src/branding.rc)
target_link_libraries(FoniasUpdate PRIVATE shell32)

foreach(target FoniasVideo FoniasVirtualCamera FoniasCapture FoniasCaptureUtility FoniasCameraSetup FoniasUpdate)
    target_compile_definitions(${target} PRIVATE NOMINMAX)
    target_compile_options(${target} PRIVATE /W4 /utf-8 /permissive-)
endforeach()

include(CTest)
if(BUILD_TESTING)
    add_executable(FoniasPreviewTest tests/preview_frames.cpp)
    target_link_libraries(FoniasPreviewTest PRIVATE FoniasVideo)
    add_test(NAME PreviewFrameHandoff COMMAND FoniasPreviewTest)
    set_tests_properties(PreviewFrameHandoff PROPERTIES TIMEOUT 10)

    add_executable(FoniasSmokeTest tests/smoke.cpp)
    target_compile_definitions(FoniasSmokeTest PRIVATE NOMINMAX)
    target_link_libraries(FoniasSmokeTest PRIVATE FoniasCapture strmiids oleaut32)
    add_test(NAME VirtualCameraFanOut COMMAND FoniasSmokeTest "$<TARGET_FILE:FoniasVirtualCamera>")
    set_tests_properties(VirtualCameraFanOut PROPERTIES TIMEOUT 20)

    add_executable(FoniasRegistrationTest tests/registration.cpp)
    target_compile_definitions(FoniasRegistrationTest PRIVATE NOMINMAX)
    target_link_libraries(FoniasRegistrationTest PRIVATE FoniasVideo strmiids uuid)
    add_test(NAME VirtualCameraRegistration COMMAND FoniasRegistrationTest "$<TARGET_FILE:FoniasVirtualCamera>")
    set_tests_properties(VirtualCameraRegistration PROPERTIES TIMEOUT 20)
endif()

install(TARGETS FoniasCaptureUtility FoniasCameraSetup FoniasVirtualCamera FoniasUpdate RUNTIME DESTINATION .)
install(FILES README.md DESTINATION .)
install(FILES third_party/directshow/LICENSE DESTINATION . RENAME Microsoft-DirectShow-LICENSE.txt)
install(FILES assets/fonts/LICENSE.txt DESTINATION . RENAME Inter-LICENSE.txt)
install(FILES assets/fonts/Noto-CJK-OFL.txt DESTINATION .)

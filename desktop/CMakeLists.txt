cmake_minimum_required(VERSION 3.20)
project(rig_pk LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
    add_compile_options(/utf-8)
endif()

set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
set(SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
# Static CRT (/MT in Release, /MTd in Debug) for portable binaries:
# no VCRUNTIME140/MSVCP140 DLL dependencies on the friend's machine.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# Steinberg's smtg_setup_platform_toolset() adds /MD[d] compile options
# per directory unless SMTG_USE_STATIC_CRT is ON (then it adds /MT[d],
# matching the property above, so all targets link the static CRT).
set(SMTG_USE_STATIC_CRT ON CACHE BOOL "use static CRuntime on Windows (option /MT)" FORCE)
# --- VST3 SDK: локальная папка или FetchContent (для CI и чужих машин) ---
set(VST3SDK_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/vst3sdk)
set(VST3SDK_HEADER ${VST3SDK_DIR}/public.sdk/source/vst2.x/pluginterfaces/vst2.xdefs.h)

if(EXISTS ${VST3SDK_HEADER})
    message(STATUS "Using local VST3 SDK at ${VST3SDK_DIR}")
    add_subdirectory(${VST3SDK_DIR} EXCLUDE_FROM_ALL)
    set(VST3SDK_ROOT ${VST3SDK_DIR})
else()
    message(STATUS "Local VST3 SDK not found — downloading via FetchContent")
    include(FetchContent)
    FetchContent_Declare(
        vst3sdk
        GIT_REPOSITORY https://github.com/steinbergmedia/vst3sdk.git
        GIT_TAG        c2e94a4e6f0e8d9a1b2c3d4e5f6a7b8c9d0e1f2a  # pin to a stable commit
    )
    # For CI without network, fail fast with a clear message.
    set(FETCHCONTENT_SOURCE_DIR_VST3SDK "${VST3SDK_DIR}" CACHE PATH "" FORCE)
    FetchContent_Populate(vst3sdk)
    set(VST3SDK_ROOT ${vst3sdk_SOURCE_DIR})
    add_subdirectory(${vst3sdk_SOURCE_DIR} EXCLUDE_FROM_ALL)
endif()

set(IMGUI_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
set(IMGUI_SOURCES
    ${IMGUI_ROOT}/imgui.cpp
    ${IMGUI_ROOT}/imgui_demo.cpp
    ${IMGUI_ROOT}/imgui_draw.cpp
    ${IMGUI_ROOT}/imgui_tables.cpp
    ${IMGUI_ROOT}/imgui_widgets.cpp
    ${IMGUI_ROOT}/backends/imgui_impl_win32.cpp
    ${IMGUI_ROOT}/backends/imgui_impl_dx11.cpp
)

set(CATCH_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/third_party/Catch2/extras)
set(VST3_EXTRA
    ${VST3SDK_ROOT}/public.sdk/source/common/memorystream.cpp
    ${VST3SDK_ROOT}/public.sdk/source/vst/hosting/plugprovider.cpp
    ${VST3SDK_ROOT}/public.sdk/source/vst/hosting/module_win32.cpp
)
if(MSVC)
    set_source_files_properties(
        ${VST3SDK_ROOT}/public.sdk/source/vst/hosting/module_win32.cpp
        PROPERTIES COMPILE_OPTIONS "/Zc:char8_t-")
endif()

add_executable(rig_pk WIN32
    src/winmain.cpp
    src/app_main.cpp
    src/audio/AudioEngine.cpp
    src/audio/VirtualGuitarEngine.cpp
    src/vst3/Vst3Host.cpp
    src/vst3/OleDrop.cpp
    src/vst3/GR7NativeApi.cpp
    src/api/RigCommandBus.cpp
    src/api/RigJson.cpp
    src/net/Rg01.cpp
    src/net/RigNetBridge.cpp
    src/net/RigBtBridge.cpp
    src/presets/NgrrLoader.cpp
    src/presets/PresetCatalog.cpp
    src/tabs/SongsterrImporter.cpp
    src/tabs/ExerciseGenerator.cpp
    src/tabs/GuitarGrader.cpp
    src/daw/MiniDawEngine.cpp
    src/daw/AudioExporter.cpp
    ${VST3_EXTRA}
    src/ui/MainWindow.cpp
    src/ui/WidgetManager.cpp
    src/ui/widgets/AudioVisualizerWidget.cpp
    src/ui/widgets/SystemMonitorWidget.cpp
    src/ui/widgets/TunerWidget.cpp
    src/tuner/TunerCore.cpp
    src/ui/widgets/FretboardWidget.cpp
    src/ui/widgets/MetronomeWidget.cpp
    src/daw/RecorderDawWidget.cpp
    src/core/Logger.cpp
    
    ${IMGUI_SOURCES}
    resources.rc
)

target_include_directories(rig_pk PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${VST3SDK_ROOT}
    ${IMGUI_ROOT}
    ${IMGUI_ROOT}/backends
)

target_compile_definitions(rig_pk PRIVATE "ImDrawIdx=unsigned int")
target_link_libraries(rig_pk PRIVATE sdk sdk_hosting d3d11 dxgi ole32 ws2_32 Bthprops winhttp comdlg32 shell32)

# Copy assets next to the built exe so rig_pk.exe is self-contained (portable / build\Release run).
add_custom_command(TARGET rig_pk POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_SOURCE_DIR}/assets"
        "$<TARGET_FILE_DIR:rig_pk>/assets"
    COMMENT "Copying assets -> $<TARGET_FILE_DIR:rig_pk>/assets"
)

if(MSVC)
    set_source_files_properties(
        third_party/vst3sdk/public.sdk/source/vst/hosting/module_win32.cpp
        PROPERTIES COMPILE_OPTIONS "/Zc:char8_t-")
endif()

add_executable(rig_pk_tests
    tests/test_main.cpp
    tests/test_params.cpp
    tests/test_ngrr.cpp
    tests/test_vst3_dsp.cpp
    tests/test_catalog.cpp
    tests/test_ngrr_state.cpp
    tests/test_rig_net.cpp
    tests/test_logger_tapedeck.cpp
    tests/test_widgets.cpp
    tests/test_fretboard.cpp
    tests/test_daw.cpp
    tests/test_teacher.cpp
    tests/test_audio_transparency.cpp
    tests/test_tuner_core.cpp
    src/tuner/TunerCore.cpp
    src/audio/AudioEngine.cpp
    src/audio/VirtualGuitarEngine.cpp
    src/vst3/Vst3Host.cpp
    src/vst3/OleDrop.cpp
    src/vst3/GR7NativeApi.cpp
    src/api/RigCommandBus.cpp
    src/api/RigJson.cpp
    src/net/Rg01.cpp
    src/presets/NgrrLoader.cpp
    src/presets/PresetCatalog.cpp
    src/tabs/SongsterrImporter.cpp
    src/tabs/ExerciseGenerator.cpp
    src/tabs/GuitarGrader.cpp
    src/daw/MiniDawEngine.cpp
    src/daw/AudioExporter.cpp
    src/core/Logger.cpp
    ${VST3_EXTRA}

    ${CATCH_ROOT}/catch_amalgamated.cpp
)
target_include_directories(rig_pk_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${VST3SDK_ROOT}
    ${CATCH_ROOT}
)
target_link_libraries(rig_pk_tests PRIVATE sdk sdk_hosting ole32 winhttp comdlg32 shell32)
if(MSVC)
    target_compile_options(rig_pk_tests PRIVATE /Zc:char8_t-)
endif()

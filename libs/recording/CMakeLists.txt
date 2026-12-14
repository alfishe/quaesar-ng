# Audio/video recording encoders, ported from unreal-ng (core/recording).
# src/ follows unreal-ng so it can be re-synced (local fixes: DSD upsampling filter and 48 kHz family, AV1 and FFV1
# in the ffmpeg encoder); compat/ holds the few unreal-ng headers it needs.
file(GLOB_RECURSE RECORDING_SOURCES CONFIGURE_DEPENDS src/*.cpp compat/*.cpp)
if(APPLE)
    enable_language(OBJCXX)
    file(GLOB_RECURSE RECORDING_MM CONFIGURE_DEPENDS src/*.mm)
    list(APPEND RECORDING_SOURCES ${RECORDING_MM})
endif()

add_library(recording STATIC ${RECORDING_SOURCES})
target_include_directories(recording PUBLIC src compat)
set_target_properties(recording PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)

if(WIN32)
    # windows.h's min/max macros break std::min/std::max in the sources (unreal-ng sets this globally)
    target_compile_definitions(recording PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
endif()

find_package(Threads REQUIRED)
target_link_libraries(recording PUBLIC Threads::Threads)
if(APPLE)
    foreach(fw Foundation CoreFoundation AVFoundation CoreMedia CoreVideo VideoToolbox AudioToolbox IOSurface)
        target_link_libraries(recording PUBLIC "-framework ${fw}")
    endforeach()
elseif(WIN32)
    target_link_libraries(recording PUBLIC d3d11 dxgi mfplat mfuuid mf ole32)
else()
    target_link_libraries(recording PUBLIC ${CMAKE_DL_LIBS})
endif()

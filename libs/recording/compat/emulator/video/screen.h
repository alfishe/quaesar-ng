#pragma once
// Stand-in for unreal-ng's screen.h: the frame description the encoders consume.
#include <cstddef>
#include <cstdint>

enum VideoModeEnum : uint8_t
{
    M_NUL = 0
};

struct FramebufferDescriptor
{
    VideoModeEnum videoMode = M_NUL;

    uint16_t width = 0;
    uint16_t height = 0;

    uint8_t* memoryBuffer = nullptr;  // R,G,B,A, width * 4 bytes per row
    size_t memoryBufferSize = 0;
};

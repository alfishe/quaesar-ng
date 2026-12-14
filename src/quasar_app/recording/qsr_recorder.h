#pragma once
// Audio/video recording of the emulated machine. The encoders live in libs/recording (ported from unreal-ng);
// this is the quaesar side: options, backend selection and the frame/sound hand-off.
#include <cstddef>
#include <cstdint>
#include <string>

namespace qsr::recording {

struct Options {
    std::string file = "quaesar.mp4";  // the extension picks the container
    std::string videoCodec = "h264";   // h264, hevc, vp9, vp8, gif, apng, webp or "none" (sound only)
    std::string audioCodec = "aac";    // aac, mp3, opus, flac, vorbis, pcm_s16le or "none"
    std::string backend = "auto";      // auto, native, ffmpeg
    std::string accel = "auto";        // auto, hardware, software
    std::string profile = "native";    // native, 1080p, 1440p, 4k
    std::string area = "overscan";     // screen (320x256), overscan (376x286), full (754x576)
    uint32_t videoKbps = 0;            // 0 = encoder default
    uint32_t audioKbps = 0;
    uint32_t scale = 1;         // integer nearest upscale, 1..4
    int quality = 8;            // 0 (fastest) .. 10 (best)
    double delaySec = 0;        // emulated seconds to skip before recording starts
    double durationSec = 0;     // emulated seconds to record, 0 = until stopped
    bool quitWhenDone = false;  // quit the emulator after durationSec
};

// Stores the options used by start(); armNow also starts recording as soon as the machine produces output.
void configure(const Options& options, bool armNow);
// Start or stop from the UI (hotkey).
void toggle();
// Finalize the file; safe to call when nothing is being recorded.
void shutdown();
// A recording could not be started or finished with an error.
bool failed();

// Emulation thread: one finished frame, 32 bit pixels 0x00RRGGBB, `pitch` bytes between rows.
void onFrame(const uint8_t* pixels, int width, int height, size_t pitch, float frameRate);
// Emulation thread: interleaved signed 16 bit sound as produced by Paula.
void onAudio(const int16_t* samples, size_t bytes, int sampleRate, int channels);

}  // namespace qsr::recording

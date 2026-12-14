#include "qsr_recorder.h"

#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <memory>
#include <mutex>
#include <vector>

#include "common/encoder_base.h"
#include "common/encoderconfig.h"
#include "common/framescaler.h"
#include "emulator/video/screen.h"
#include "encoders/dsd/dsd_encoder.h"
#include "encoders/ffmpeg_pipe_encoder.h"
#include "encoders/gif_encoder.h"
#include "ffmpeg_probe.h"
#include "platform_encoder.h"
#include "realtime_estimator.h"
#include "recordingrequest.h"

namespace qsr::recording {
namespace {

// The standard PAL display window inside the 754x576 (hires, line doubled) frame.
constexpr int kScreenLeft = 37;  // lores pixels
constexpr int kScreenTop = 16;   // non-interlaced lines
constexpr int kScreenWidth = 320;
constexpr int kScreenHeight = 256;

struct Recorder {
    std::mutex mutex;
    Options options;
    bool armed = false;
    bool failed = false;
    bool fromHotkey = false;  // never overwrite a file then
    std::string file;         // of the running recording
    EncoderPtr encoder;
    // What the machine produces (known after the first callbacks)
    int sampleRate = 0;
    int channels = 0;
    // The running recording
    bool hasSound = false;
    uint32_t width = 0;
    uint32_t height = 0;
    double frameRate = 50.0;
    double audioTime = 0;  // emulated seconds of sound received since the start: the clock of the file
    double skipped = 0;    // emulated seconds skipped because of delaySec
    uint64_t frames = 0;
    std::vector<uint8_t> picture;
    FrameScaler::Scaler scaler;
};

Recorder g_rec;

void log(const std::string& text) {
    fprintf(stderr, "recording: %s\n", text.c_str());
}

std::string extensionOf(const std::string& file) {
    const size_t dot = file.rfind('.');
    std::string ext = dot == std::string::npos ? "" : file.substr(dot + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return ext;
}

bool isAudioOnly(const Options& o) {
    const std::string ext = extensionOf(o.file);
    return o.videoCodec.empty() || o.videoCodec == "none" || ext == "wav" || ext == "flac" || ext == "mp3" ||
           ext == "ogg" || ext == "dsf" || ext == "dff";
}

// Crop (and for the lores areas decimate) the UAE frame into R,G,B,A.
void convertFrame(const Options& o, const uint8_t* pixels, int width, int height, size_t pitch,
                  std::vector<uint8_t>& out, uint32_t& outW, uint32_t& outH) {
    const int step = o.area == "full" ? 1 : 2;
    int left = 0, top = 0;
    int w = width / step, h = height / step;
    if (o.area == "screen" && w >= kScreenLeft + kScreenWidth && h >= kScreenTop + kScreenHeight) {
        left = kScreenLeft;
        top = kScreenTop;
        w = kScreenWidth;
        h = kScreenHeight;
    }
    w &= ~1;  // 4:2:0 codecs need even sizes
    h &= ~1;
    out.resize((size_t)w * h * 4);
    for (int y = 0; y < h; y++) {
        const uint32_t* src = reinterpret_cast<const uint32_t*>(pixels + (size_t)(top + y) * step * pitch);
        uint8_t* dst = &out[(size_t)y * w * 4];
        for (int x = 0; x < w; x++, dst += 4) {
            const uint32_t p = src[(left + x) * step];
            dst[0] = (uint8_t)(p >> 16);
            dst[1] = (uint8_t)(p >> 8);
            dst[2] = (uint8_t)p;
            dst[3] = 0xff;
        }
    }
    outW = (uint32_t)w;
    outH = (uint32_t)h;
}

void outputSize(const Options& o, uint32_t srcW, uint32_t srcH, uint32_t& w, uint32_t& h) {
    if (o.profile == "1080p") {
        w = 1920, h = 1080;
    } else if (o.profile == "1440p") {
        w = 2560, h = 1440;
    } else if (o.profile == "4k") {
        w = 3840, h = 2160;
    } else {
        const uint32_t scale = std::clamp<uint32_t>(o.scale, 1, 4);
        w = srcW * scale, h = srcH * scale;
    }
}

// The same backend rules as unreal-ng's RecordingManager: one encoder, no silent fallback.
EncoderPtr createEncoder(const EncoderConfig& config, const Options& o, bool audioOnly, std::string& error) {
    const std::string ext = config.container;
    auto start = [&](EncoderPtr encoder) -> EncoderPtr {
        if (encoder && encoder->Start(g_rec.file, config))
            return encoder;
        error = encoder ? encoder->GetLastError() : "this encoder does not support the request";
        return nullptr;
    };

    // The ffmpeg encoder would quietly write H.264 for a codec it does not know
    const char* known[] = {"", "h264", "hevc", "h265", "vp8", "vp9", "av1", "ffv1", "gif", "apng", "webp"};
    if (std::find(std::begin(known), std::end(known), config.videoCodec) == std::end(known)) {
        error = "unsupported video codec '" + config.videoCodec + "'";
        return nullptr;
    }
    if (config.videoCodec == "ffv1" && ext != "mkv" && ext != "avi" && ext != "mov") {
        error = "ffv1 goes into mkv, avi or mov";
        return nullptr;
    }
    if (ext == "dsf" || ext == "dff")
        return start(std::make_unique<DSDEncoder>());
    if (!audioOnly && (config.videoCodec == "gif" || ext == "gif"))
        return start(std::make_unique<GIFEncoder>());

    const bool nativeCombination =
        !audioOnly && RecordingRequest::IsNativeCombination(config.videoCodec, ext, config.audioCodec);
    bool native = o.backend == "native";
    if (o.backend == "auto")
        native = o.accel != "software" && nativeCombination && PlatformEncoderFactory::isNativeAvailable();
    if (native) {
        if (!nativeCombination || !PlatformEncoderFactory::isNativeAvailable()) {
            error = "the native encoder writes only h264/hevc + aac into mp4/mov, where the platform has one";
            return nullptr;
        }
        return start(PlatformEncoderFactory::createNativeEncoder(config));
    }

    const std::string ffmpeg = FFmpegProbe::findFFmpeg();
    if (ffmpeg.empty()) {
        error = "ffmpeg not found on PATH";
        return nullptr;
    }
    if (o.accel == "hardware") {
        const FFmpegProbe::HWAccelInfo hw = FFmpegProbe::detectHWAccel(ffmpeg);
        if (!hw.videoToolbox && !hw.nvenc && !hw.qsv && !hw.vaapi && !hw.amf) {
            error = "hardware acceleration requested, but this machine has no GPU encoder";
            return nullptr;
        }
    }
    auto pipe = std::make_unique<FFmpegPipeEncoder>();
    pipe->setFFmpegPath(ffmpeg);
    // Every frame matters more than real time: the emulation waits when the encoder falls behind
    pipe->setBlocking(true);
    return start(std::move(pipe));
}

// name.ext, else name-2.ext, name-3.ext ... : the first that does not exist yet
std::string unusedName(const std::string& file) {
    const std::filesystem::path path = file;
    std::filesystem::path candidate = path;
    std::error_code ec;
    for (int n = 2; std::filesystem::exists(candidate, ec); n++) {
        candidate = path;
        candidate.replace_filename(path.stem().string() + "-" + std::to_string(n) + path.extension().string());
    }
    return candidate.string();
}

void requestQuit() {
    SDL_Event event = {};
    event.type = SDL_QUIT;
    SDL_PushEvent(&event);
}

bool startLocked(uint32_t srcW, uint32_t srcH, float frameRate) {
    Recorder& r = g_rec;
    const Options& o = r.options;
    const bool audioOnly = isAudioOnly(o);

    EncoderConfig config;
    outputSize(o, srcW, srcH, config.videoWidth, config.videoHeight);
    if (audioOnly)
        config.videoWidth = config.videoHeight = 0;
    config.videoCodec = audioOnly ? "" : o.videoCodec;
    config.frameRate = frameRate > 1.0f ? frameRate : 50.0f;
    config.videoBitrate = o.videoKbps;
    config.audioCodec = RecordingRequest::NormalizeAudioCodec(o.audioCodec);
    // Animated pictures have no sound track
    const std::string ext = extensionOf(o.file);
    if (!audioOnly && (ext == "gif" || ext == "apng" || ext == "webp"))
        config.audioCodec.clear();
    config.audioChannels = config.audioCodec.empty() ? 0 : (uint32_t)r.channels;
    config.audioSampleRate = (uint32_t)r.sampleRate;
    config.audioBitrate = o.audioKbps ? o.audioKbps : 192;
    config.qualityPreset = o.quality;
    config.useHardwareAccel = o.accel != "software";
    config.container = ext;
    // The encoder's own fixed frame path writes H.264 / HEVC only and would replace any other codec; the others get
    // the picture already scaled (onFrame)
    config.fixedOutput = o.profile != "native" && ext != "webm" &&
                         (config.videoCodec == "h264" || config.videoCodec == "hevc" || config.videoCodec == "h265");

    r.file = r.fromHotkey ? unusedName(o.file) : o.file;
    std::string error;
    r.encoder = createEncoder(config, o, audioOnly, error);
    if (!r.encoder) {
        log("cannot start " + r.file + ": " + error);
        r.armed = false;
        r.failed = true;
        return false;
    }
    r.hasSound = config.audioChannels > 0;
    r.width = audioOnly ? 0 : config.videoWidth;
    r.height = audioOnly ? 0 : config.videoHeight;
    r.frameRate = config.frameRate;
    r.audioTime = 0;
    r.frames = 0;
    log("started " + r.file + " (" + r.encoder->GetDisplayName() + ", " + std::to_string(r.width) + "x" +
        std::to_string(r.height) + " @ " + std::to_string(r.frameRate) + " fps, sound " + std::to_string(r.sampleRate) +
        " Hz x" + std::to_string(r.channels) + ")");
    return true;
}

void stopLocked() {
    Recorder& r = g_rec;
    r.armed = false;
    if (!r.encoder)
        return;
    r.encoder->Stop();
    const std::string error = r.encoder->GetLastError();
    if (auto* pipe = dynamic_cast<FFmpegPipeEncoder*>(r.encoder.get()); pipe && !error.empty())
        log(pipe->getDiagnostics());
    if (!error.empty())
        r.failed = true;
    log("finished " + r.file + ": " + std::to_string(r.frames) + " frames, " + std::to_string(r.audioTime) + " s" +
        (error.empty() ? "" : " (error: " + error + ")"));
    r.encoder.reset();
}

}  // namespace

void configure(const Options& options, bool armNow) {
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    g_rec.options = options;
    g_rec.armed = armNow;
    g_rec.skipped = 0;
}

void toggle() {
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    if (g_rec.armed) {
        stopLocked();
    } else {
        g_rec.armed = true;
        g_rec.options.delaySec = 0;
        g_rec.fromHotkey = true;
    }
}

void shutdown() {
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    stopLocked();
}

bool failed() {
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    return g_rec.failed;
}

void onFrame(const uint8_t* pixels, int width, int height, size_t pitch, float frameRate) {
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    Recorder& r = g_rec;
    // The sound format must be known before an encoder can open its file
    if (!r.armed || r.sampleRate == 0 || r.skipped < r.options.delaySec)
        return;

    uint32_t srcW = 0, srcH = 0;
    convertFrame(r.options, pixels, width, height, pitch, r.picture, srcW, srcH);
    if (!r.encoder && !startLocked(srcW, srcH, frameRate)) {
        if (r.options.quitWhenDone)
            requestQuit();
        return;
    }
    if (r.width == 0)
        return;

    // Constant frame rate paced by the sound clock: a frame the core did not deliver is repeated, an extra one
    // is dropped, so picture and sound cannot drift apart
    const uint64_t due = (uint64_t)std::llround(r.audioTime * r.frameRate);
    if (r.frames >= due)
        return;
    // Nearest upscale, or the fit (aspect kept, black bars) into a fixed 1080p/1440p/4K frame
    const uint8_t* out = r.picture.data();
    if (srcW != r.width || srcH != r.height)
        out = r.scaler.Scale(r.picture.data(), srcW, srcH, r.width, r.height);
    if (!out)
        return;
    FramebufferDescriptor fb;
    fb.width = (uint16_t)r.width;
    fb.height = (uint16_t)r.height;
    fb.memoryBuffer = const_cast<uint8_t*>(out);
    fb.memoryBufferSize = (size_t)r.width * r.height * 4;
    while (r.frames < due) {
        r.encoder->OnVideoFrame(fb, (double)r.frames / r.frameRate);
        r.frames++;
    }
}

void onAudio(const int16_t* samples, size_t bytes, int sampleRate, int channels) {
    bool quit = false;
    {
        std::lock_guard<std::mutex> lock(g_rec.mutex);
        Recorder& r = g_rec;
        r.sampleRate = sampleRate;
        r.channels = channels;
        if (!r.armed || sampleRate <= 0 || channels <= 0)
            return;
        const size_t count = bytes / sizeof(int16_t);
        const double seconds = (double)(count / channels) / sampleRate;
        if (r.skipped < r.options.delaySec) {
            r.skipped += seconds;
            return;
        }
        if (!r.encoder)
            return;
        if (r.hasSound)
            r.encoder->OnAudioSamples(samples, count, r.audioTime);
        r.audioTime += seconds;
        if (r.options.durationSec > 0 && r.audioTime >= r.options.durationSec) {
            quit = r.options.quitWhenDone;
            stopLocked();
        }
    }
    if (quit) {
        requestQuit();
    }
}

}  // namespace qsr::recording

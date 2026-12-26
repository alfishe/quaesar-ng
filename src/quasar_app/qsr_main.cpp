#include <SDL.h>
#include <nfd.h>
#include <qd/app/appPartsMgr.h>
#include <qd/app/application.h>
#include <qd/thread/thread.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include "amDebugger/debuggerWndApp.h"
#include "cli11/CLI11.hpp"
#include "crashhandler/crashhandler.h"
#include "qsr_application.h"
#include "qsr_config.h"
#include "qsr_main_wnd_client_app.h"  // g_cfg_vm_wnd (CfgQsrMain)
#include "qsr_operations.h"           // isSnapshotFile
#include "quaesar.h"
#include "recording/qsr_recorder.h"
#include "uae_imp/uae_server_thread.h"
#include "vm_player_selector.h"  // VmPlayersSelector::isKnownCoreId


#ifdef WIN32
#define SDL_MAIN_NEEDED
#include <SDL_main.h>
#else
// WTF SDL2MAIN_LIBRARY - I can't to build it on MacOs
#define SDL_main main
#endif  // WIN32


// Quaesar main
int SDL_main(int argc, char* argv[]) {
    // Install crash handler as early as possible
    auto crashHandler = std::unique_ptr<CrashHandler>(CrashHandler::create());
    crashHandler->install();

    // read options from CLI

    CLI::App cliApp{"Quaesar"};
    cliApp.allow_extras();
    cliApp.add_option("input", g_cfg_startup.input,
                      "Executable or image file (adf, dms)");  // ->check(CLI::ExistingFile);
    cliApp.add_option("-k,--kickstart", g_cfg_startup.kickRomPath,
                      "Path to the kickstart ROM");  // ->check(CLI::ExistingFile);
    cliApp.add_option("--serial_port", g_cfg_startup.serialPort, "Serial port path");
    cliApp.add_option("-s", g_cfg_startup.uaeExtArgs,
                      "key followed by the original WinUAE commands. Example:\n"
                      "   quaesar.exe -k c:\\Amiga\\KICK13.rom -s filesystem=rw,dh0:c:\\Amiga\\hd0");

    std::string engineId;
    cliApp.add_option("--engine", engineId, "Emulation engine to use (uae, vamiga, ...)");

    // Memory sizes. Accept "512k", "1m", "2m", "8m" etc; a bare number means MB.
    std::string chipRam, fastRam, slowRam;
    cliApp.add_option("--chip-ram", chipRam,
                      "Chip RAM size: 256k, 512k, 1m, 1.5m, 2m, 4m, 8m (same as -s chipmem_size=N)");
    cliApp.add_option("--fast-ram", fastRam, "Zorro-II fast RAM size: 0, 1m, 2m, 4m, 8m (same as -s fastmem_size=N)");
    cliApp.add_option("--slow-ram", slowRam,
                      "Slow (trapdoor) RAM size: 0, 256k, 512k, 1m, 1.5m (same as -s bogomem_size=N)");

    cliApp.add_option("--sound-engine", g_cfg_startup.soundEngine,
                      "Sound engine: 'native' (default, core's own path) or 'pwm' "
                      "(CIC/boxcar resampling + punch enhancement)");
    cliApp.add_flag("--sound-punch,!--no-sound-punch", g_cfg_startup.soundPunch,
                    "Enable/disable punch transient enhancement (pwm sound engine only, default on)");
    cliApp.add_option("--sound-room", g_cfg_startup.soundRoom,
                      "Room simulation for headphones (pwm sound engine only): "
                      "off, -15db, -14db, -13db, -12db, -9db");
    qsr::recording::Options rec;
    std::string recordFile;
    cliApp.add_option("--record", recordFile, "Record to this file (.mp4 .mov .mkv .webm .gif .wav .flac .dsf ...)");
    cliApp.add_option("--record-vcodec", rec.videoCodec, "h264, hevc, av1, vp8, vp9, ffv1, gif, apng, webp, none");
    cliApp.add_option("--record-acodec", rec.audioCodec, "aac, mp3, opus, flac, vorbis, pcm_s16le, none");
    cliApp.add_option("--record-backend", rec.backend, "auto, native, ffmpeg")
        ->check(CLI::IsMember({"auto", "native", "ffmpeg"}));
    cliApp.add_option("--record-accel", rec.accel, "auto, hardware, software")
        ->check(CLI::IsMember({"auto", "hardware", "software"}));
    cliApp.add_option("--record-profile", rec.profile, "native, 1080p, 1440p, 4k")
        ->check(CLI::IsMember({"native", "1080p", "1440p", "4k"}));
    cliApp.add_option("--record-area", rec.area, "screen (320x256), overscan (376x286), full (754x576)")
        ->check(CLI::IsMember({"screen", "overscan", "full"}));
    cliApp.add_option("--record-scale", rec.scale, "Integer upscale 1..4 (native profile)")->check(CLI::Range(1, 4));
    cliApp.add_option("--record-vbitrate", rec.videoKbps, "Video bitrate, kbps");
    cliApp.add_option("--record-abitrate", rec.audioKbps, "Audio bitrate, kbps");
    cliApp.add_option("--record-quality", rec.quality, "0 (fastest) .. 10 (best)")->check(CLI::Range(0, 10));
    cliApp.add_option("--record-delay", rec.delaySec, "Emulated seconds to skip first");
    cliApp.add_option("--record-duration", rec.durationSec, "Emulated seconds to record (0 = until exit)");
    cliApp.add_flag("--record-quit", rec.quitWhenDone, "Quit when --record-duration is reached");
    try {
        cliApp.parse(argc, argv);
    } catch (const CLI::ParseError& e) {
        return cliApp.exit(e);
    }

    if (!recordFile.empty())
        rec.file = recordFile;
    qsr::recording::configure(rec, !recordFile.empty());

    // Translate the memory switches into WinUAE config keys and put them into
    // the -s list (after any quickstart, before explicit memory keys).
    {
        std::vector<std::string> memArgs;
        auto addMem = [&](const char* flag, const std::string& v, const char* key, int unitKb) -> bool {
            if (v.empty())
                return true;
            int kb = qsr::operations::parseRamSizeKb(v);
            if (kb == 256 && unitKb == 512) {  // UAE encodes 256KB chip RAM as chipmem_size=0
                memArgs.push_back(std::string(key) + "=0");
                return true;
            }
            if (kb < 0 || (kb % unitKb) != 0) {
                fprintf(stderr, "ERROR: invalid %s value '%s' (use e.g. 512k, 1m, 2m; must be a multiple of %dk)\n",
                        flag, v.c_str(), unitKb);
                return false;
            }
            memArgs.push_back(std::string(key) + "=" + std::to_string(kb / unitKb));
            return true;
        };
        // UAE units: chipmem_size in 512KB, bogomem_size in 256KB, fastmem_size in MB.
        if (!addMem("--chip-ram", chipRam, "chipmem_size", 512) ||
            !addMem("--fast-ram", fastRam, "fastmem_size", 1024) || !addMem("--slow-ram", slowRam, "bogomem_size", 256))
            return 1;
        // The -s list is applied in order and quickstart=... resets the memory
        // sizes to the model's: the switches go right after the last
        // quickstart, so they change the chosen model and a later -s still wins.
        auto& ext = g_cfg_startup.uaeExtArgs;
        auto pos = ext.begin();
        for (auto it = ext.begin(); it != ext.end(); ++it)
            if (it->rfind("quickstart=", 0) == 0)
                pos = it + 1;
        ext.insert(pos, memArgs.begin(), memArgs.end());
    }

    // Detect snapshot files in the input positional argument.
    // If the input is a .uss or .vasnap file (by magic bytes or extension),
    // move it to snapshotPath so it's loaded after emulator init instead
    // of being treated as a disk image.
    if (!g_cfg_startup.input.empty()) {
        if (qsr::operations::isSnapshotFile(g_cfg_startup.input)) {
            g_cfg_startup.snapshotPath = g_cfg_startup.input;
            g_cfg_startup.input.clear();
            printf("Startup: detected snapshot file, will load after init\n");
        }
    }

    // Apply --engine selection with validation.
    // Default engine is already WinUae (set in CfgQsrMain); only override
    // if the user passed --engine and the id maps to a known engine.
    // Lookup is case-insensitive ("vAmiga", "VAMIGA", "vamiga" all work).
    if (!engineId.empty()) {
        qsr::EngineId engine = qsr::engineIdFromStr(engineId.c_str());
        if (engine == qsr::EngineId::Unknown) {
            SDL_Log("Unknown engine '%s', falling back to 'uae'", engineId.c_str());
            qsr::g_cfg_vm_wnd.engine = qsr::EngineId::WinUae;
        } else {
            qsr::g_cfg_vm_wnd.engine = engine;
        }
    }

    // Validate kickstart ROM exists before starting any subsystem.
    // Without a valid ROM both UAE and vAmiga engines are non-functional,
    // so there's no point proceeding to SDL init, window creation, etc.
    if (!g_cfg_startup.kickRomPath.empty()) {
        if (FILE* f = fopen(g_cfg_startup.kickRomPath.c_str(), "rb")) {
            fclose(f);
        } else {
            fprintf(stderr, "ERROR: Kickstart ROM not found: '%s'\n", g_cfg_startup.kickRomPath.c_str());
            return 1;
        }
    }

    // initialize SDL

    // Suppress SDL's built-in NSLog output — write_log() routes through
    // SDL_LogMessageV which triggers NSLog on macOS. NSLog is extremely
    // expensive (CoreFoundation + mutex + kdebug_trace syscall) and the
    // emulator generates thousands of log lines per second during boot,
    // burning a full CPU core. The qd::logConsole() path in write_log()
    // still works for internal debug output.
    // SDL_LogSetPriority(SDL_LOG_CATEGORY_APPLICATION, SDL_LOG_PRIORITY_ERROR);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0) {
        SDL_Log("Unable to initialize SDL: %s", SDL_GetError());
        return 1;
    }
    atexit(&SDL_Quit);

    // create Quaesar app
    {
        g_pApp = new qsr::QuaesarApplication();
        qd::CreateApplicationParams prm;
        g_pApp->onConstruct(prm);
    }

    // initialize NFD
    // Only the file dialogs need it, and it needs a desktop session: without one (headless) run on
    // On macOS it also puts an icon in the Dock, so do not start it for a video driver without windows
    const char* videoDriver = SDL_GetCurrentVideoDriver();
    const bool isHeadless = videoDriver && (!strcmp(videoDriver, "dummy") || !strcmp(videoDriver, "offscreen"));
    const bool nfdReady = !isHeadless && NFD_Init() == NFD_OKAY;
    if (!nfdReady && !isHeadless)
        fprintf(stderr, "NFD_Init failed, file dialogs are not available: %s\n", NFD_GetError());

    // app main loop
    ::g_pApp->initialize();
    ::g_pApp->doMainLoop();

    // destroy app
    ::g_pApp->destroy();
    ::g_pApp->releaseEmulatorBuffers();
    qsr::recording::shutdown();
    if (nfdReady)
        NFD_Quit();
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return UaeServerThread::hasStartFailed() || qsr::recording::failed() ? 1 : 0;
}

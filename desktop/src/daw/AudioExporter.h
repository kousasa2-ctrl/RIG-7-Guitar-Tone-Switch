#pragma once
#include "daw/DawTypes.h"
#include <string>

enum class ExportFormat { Wav24, Flac, Mp3_320k, OggOpus };
enum class ExportScope { FullMix, BackingOnly, VocalOnly, GuitarOnly };

struct ExportOptions {
    ExportFormat format = ExportFormat::Wav24;
    ExportScope scope = ExportScope::FullMix;
    bool normalize = false;
    std::string outPath;
};

class AudioExporter {
public:
    // Offline render to WAV (always possible). Returns true on success.
    static bool RenderOfflineMixToWav(const TimelineSnapshot& snap, const std::string& wavPath, ExportScope scope, bool normalize, std::string& err);

    // Export: uses ffmpeg if available, otherwise falls back to WAV.
    // Returns final output path (may differ from requested if fallback).
    static bool Export(const TimelineSnapshot& snap, const ExportOptions& opt, const std::string& ffmpegPath, std::string& finalPath, std::string& warning, std::string& err);
};

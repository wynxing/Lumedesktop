#pragma once

#include "core/music/melody_analysis.h"
#include "core/music/music_lyrics.h"
#include "core/music/music_types.h"

#include <cstddef>
#include <string_view>
#include <vector>

namespace lume::music {

// CPU side of the native music visualizer. The D3D11 + DirectWrite host lives
// in platform/windows/music/; this module smooths analysis, steps four scene
// modes, maps melody pitch contours, and computes 3D curved lyric placements
// matching platform/windows/shaders/visualizer_core.hlsl.
enum class VisualizerMode { Particles, StarRiver, Lumiere, Motif };

inline constexpr int kVisualizerParticleCount = 128;
inline constexpr int kVisualizerStarCount = 160;
inline constexpr int kVisualizerLumiereCount = 48;
inline constexpr int kVisualizerMotifCapacity = 64;

struct RgbColor {
    float r = 1.f;
    float g = 1.f;
    float b = 1.f;
};

// Resolves typed preference mode + optional effectMode into the core scene.
VisualizerMode ResolveVisualizerMode(std::string_view mode, std::string_view effectMode = {}) noexcept;
RgbColor ParseHexRgb(std::string_view hex, RgbColor fallback = {}) noexcept;

struct SpectrumFrame {
    float energy = 0;
    float beat = 0;
    float bass = 0;
    float lowMid = 0;
    float mid = 0;
    float vocal = 0;
    float treble = 0;
    float bins[kMusicAnalysisBins]{};
};

// Attack/release smoothing plus a beat envelope that rises on an energy onset
// and then decays. Non-finite input becomes silence.
class SpectrumSmoother {
public:
    void Reset();
    SpectrumFrame Update(const AudioAnalysis& analysis, float dtSeconds);

private:
    SpectrumFrame frame_;
    float followedEnergy_ = 0;
};

struct ParticleInstance {
    float x = 0;
    float y = 0;
    float z = 0;
    float size = 0;
    float r = 1;
    float g = 1;
    float b = 1;
    float a = 1;
    float seed = 0;
};

// A note already placed on the motif staff. `time` is seconds.
struct MotifNote {
    double time = 0;
    float x = 0;
    float z = 0;
};

struct MotifPitch {
    double beat = 0;
    double time = 0;
    float step = 0;
};

struct Vec3 {
    float x = 0;
    float y = 0;
    float z = 0;
};

// Staff placement used by the 音符律动 scene: four measures per row.
MotifNote PlaceMotifNote(const MotifPitch& pitch, double firstBeat, int fifths);
// Converts whole-song melody/beat analysis into placed motif notes on the staff.
std::vector<MotifNote> BuildMotifNotes(const MelodyAnalysis& melody);
// Resting on a note, or on the hop parabola during the last 0.55 s before the next onset.
Vec3 MotifBallAt(const std::vector<MotifNote>& notes, double timeSeconds);

class VisualizerEngine {
public:
    void SetMode(VisualizerMode mode);
    VisualizerMode Mode() const { return mode_; }
    void SetMotifNotes(std::vector<MotifNote> notes);
    // `timeSeconds` is the playback clock. `dtSeconds` is the frame step.
    void Update(const AudioAnalysis& analysis, double timeSeconds, float dtSeconds);
    const SpectrumFrame& Spectrum() const { return spectrum_; }
    const std::vector<ParticleInstance>& Instances() const { return instances_; }

private:
    void StepParticles(float dtSeconds);
    void StepField(double timeSeconds);
    void StepMotif(double timeSeconds);

    VisualizerMode mode_ = VisualizerMode::Particles;
    SpectrumSmoother smoother_;
    SpectrumFrame spectrum_;
    std::vector<ParticleInstance> instances_;
    std::vector<MotifNote> motifNotes_;
    struct Sim {
        float x = 0, y = 0, z = 0;
        float vx = 0, vy = 0;
        float life = 0;
        float seed = 0;
    };
    std::vector<Sim> sims_;
    bool simsReady_ = false;
};

struct LyricPlacement {
    int lineIndex = -1;
    bool translation = false;
    float x = 0;
    float y = 0;
    float z = 0;
    float scale = 1;
    float opacity = 0;
    float karaoke = 0;
    float glow = 0;
};

// Cinema lyric track. Scroll and each line's pose ease toward the active line
// instead of jumping when the clock or the active index changes.
class Lyrics3DLayout {
public:
    void SetLines(const std::vector<LyricLine>& lines, bool showTranslation);
    void Update(double timeSeconds, int activeLineIndex, float dtSeconds);
    const std::vector<LyricPlacement>& Placements() const { return placements_; }
    float TrackOffset() const { return scroll_; }
    float TrackTarget() const { return target_; }
    int ActiveLine() const { return active_; }

private:
    struct Timing {
        double start = 0;
        double end = 0;
        bool translation = false;
        float virtualIndex = 0;
    };
    struct Pose {
        bool seen = false;
        float x = 0, y = 0, z = 0;
        float scale = 1;
        float opacity = 0;
        float glow = 0;
    };

    std::vector<Timing> lines_;
    std::vector<Pose> poses_;
    std::vector<LyricPlacement> placements_;
    bool showTranslation_ = true;
    float scroll_ = 0;
    float target_ = 0;
    int active_ = -1;
};

}  // namespace lume::music

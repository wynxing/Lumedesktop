#include "core/music/visualizer_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>

namespace lume::music {
namespace {

constexpr float kPi = 3.14159265f;
constexpr double kPiD = 3.14159265358979323846;
constexpr int kCinemaLines = 5;
constexpr int kMeshBuffer = 5;
constexpr float kHopSeconds = 0.55f;
constexpr float kBallRadius = 0.085f;
constexpr float kStaffGap = 0.16f;
constexpr float kStaffTop = 0.7f;
constexpr float kStaffBottom = kStaffTop + 4.f * kStaffGap;
constexpr float kRowDistance = 3.5f;
constexpr float kMeasureWidth = 4.5f;

float Finite(double value) {
    if (!std::isfinite(value)) return 0.f;
    return static_cast<float>(value);
}

float Clamp(float value, float low, float high) {
    if (!(value > low)) return low;
    return value > high ? high : value;
}

float Clamp01(float value) { return Clamp(value, 0.f, 1.f); }

float Unit(std::uint32_t bits) {
    return static_cast<float>(bits & 0x00ffffffu) / static_cast<float>(0x00ffffffu);
}

std::uint32_t Mix(std::uint32_t value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return value;
}

float Approach(float current, float target, float rate, float dt) {
    if (!(dt > 0.f)) return current;
    const float gain = 1.f - std::exp(-rate * dt);
    return current + (target - current) * gain;
}

float BandMean(const float* bins, int begin, int end) {
    float sum = 0;
    for (int index = begin; index < end; ++index) sum += bins[index];
    return sum / static_cast<float>(end - begin);
}

float SceneScale() {
    const double scale = (16.0 - 0.055) / (6.6 - 1.46 - 0.055) *
        (std::tan(44.0 * kPiD / 360.0) / std::tan(45.0 * kPiD / 360.0));
    return static_cast<float>(scale);
}

float TrackStep() {
    constexpr float kBase = 6.1f * (128.f / 2048.f);
    constexpr float kSpread = 1.f + (1.96f - 1.f) * 0.32f;
    return kBase * kSpread * 1.06f * SceneScale();
}

float ContextSlot() { return 1.04f + (1.96f - 1.f) * 0.1f; }

float TranslatedSlot() {
    constexpr float kGap = 0.98f + (0.92f - 0.28f) * 0.36f;
    return kGap + 0.82f + 0.65f * 0.14f;
}

float TranslationDrop() {
    constexpr float kGap = 0.98f + (0.92f - 0.28f) * 0.36f;
    constexpr float kBase = 6.1f * (128.f / 2048.f);
    return -kGap * kBase * 1.04f * SceneScale();
}

float EaseTrack(float current, float target, float dt) {
    if (current == target) return target;
    const float frames = Clamp(dt * 60.f, 0.25f, 3.f);
    const float ease = 1.f - std::pow(1.f - 0.18f, frames);
    const float step = Clamp((target - current) * ease, -0.68f, 0.68f);
    return std::fabs(target - current) < 5e-4f ? target : current + step;
}

float Smooth(float value) { return value * value * (3.f - 2.f * value); }

LyricPlacement FrameAt(float relative, float karaoke, float primaryOffset) {
    const float distance = std::fabs(relative);
    const bool active = distance < 1e-3f;
    const bool cinema = std::fabs(static_cast<float>(std::lround(primaryOffset))) <=
        static_cast<float>(kCinemaLines / 2);
    const float authored = active ? 1.f : distance <= 1.001f ? 0.9f : 0.82f;
    const float depthScale = Clamp(1.f - std::min(5.5f, distance) * 0.026f, 0.84f, 1.02f);
    const float context = distance <= 1.001f ? 0.54f : 0.54f * 0.64f;
    const float visibleSpan = kCinemaLines * 0.5f * TranslatedSlot();
    const float visibility = !cinema ? 0.f : active ? 1.f : Smooth(Clamp((visibleSpan - distance) / 1.1f, 0.f, 1.f));
    const float depthFade = Clamp(1.f - distance * 0.055f, 0.54f, 1.f);
    const bool completed = relative < -1e-3f && karaoke >= 0.999f;
    LyricPlacement pose;
    pose.y = -relative * TrackStep();
    pose.z = 0.055f - std::pow(std::min(5.5f, distance), 1.06f) * 0.145f;
    pose.scale = authored * depthScale;
    if (!cinema) pose.opacity = 0;
    else if (active) pose.opacity = 1;
    else if (completed) pose.opacity = std::max(0.78f, context * depthFade * visibility);
    else pose.opacity = context * depthFade * visibility;
    pose.karaoke = karaoke;
    return pose;
}

float GlowFor(float opacity, bool active, bool translation) {
    const float scale = translation ? (active ? 0.17f : 0.06f) : (active ? 0.30f : 0.10f);
    return opacity * scale;
}

void LerpPose(LyricPlacement& pose, const LyricPlacement& target, float gain) {
    pose.x += (target.x - pose.x) * gain;
    pose.y += (target.y - pose.y) * gain;
    pose.z += (target.z - pose.z) * gain;
    pose.scale += (target.scale - pose.scale) * gain;
    pose.opacity += (target.opacity - pose.opacity) * gain;
    pose.glow += (target.glow - pose.glow) * gain;
}

ParticleInstance MakeInstance(float x, float y, float z, float size, float r, float g, float b, float a, float seed) {
    ParticleInstance instance;
    instance.x = x;
    instance.y = y;
    instance.z = z;
    instance.size = size;
    instance.r = r;
    instance.g = g;
    instance.b = b;
    instance.a = a;
    instance.seed = seed;
    return instance;
}

}  // namespace

void SpectrumSmoother::Reset() {
    frame_ = {};
    followedEnergy_ = 0;
}

SpectrumFrame SpectrumSmoother::Update(const AudioAnalysis& analysis, float dtSeconds) {
    if (!std::isfinite(dtSeconds) || dtSeconds < 0.f) dtSeconds = 0.f;
    float targetBins[kMusicAnalysisBins];
    for (std::size_t index = 0; index < kMusicAnalysisBins; ++index) {
        targetBins[index] = Clamp(Finite(analysis.bins[index]), 0.f, 4.f);
    }
    const float targetEnergy = Clamp(Finite(analysis.energy), 0.f, 4.f);
    for (std::size_t index = 0; index < kMusicAnalysisBins; ++index) {
        frame_.bins[index] = Approach(frame_.bins[index], targetBins[index], 10.f, dtSeconds);
    }
    frame_.energy = Approach(frame_.energy, targetEnergy, 8.f, dtSeconds);
    const float onset = targetEnergy - followedEnergy_;
    if (onset > 0.08f) frame_.beat = Clamp01(frame_.beat + onset);
    frame_.beat *= std::exp(-3.2f * dtSeconds);
    followedEnergy_ = Approach(followedEnergy_, targetEnergy, 4.f, dtSeconds);
    frame_.bass = BandMean(frame_.bins, 0, 4);
    frame_.lowMid = BandMean(frame_.bins, 4, 10);
    frame_.mid = BandMean(frame_.bins, 10, 16);
    frame_.vocal = BandMean(frame_.bins, 16, 22);
    frame_.treble = BandMean(frame_.bins, 22, 32);
    return frame_;
}

MotifNote PlaceMotifNote(const MotifPitch& pitch, double firstBeat, int fifths) {
    const double beat = std::isfinite(pitch.beat) ? pitch.beat : 0;
    const double origin = std::isfinite(firstBeat) ? firstBeat : 0;
    const int measure = static_cast<int>(std::floor((beat - origin) / 4.0));
    const int row = std::max(0, measure / 4);
    const int inRow = measure - row * 4;
    const float offset = static_cast<float>(beat - origin - static_cast<double>(measure) * 4.0);
    const float header = 0.95f + std::abs(fifths) * 0.2f + (row == 0 ? 0.45f : 0.f) + 0.15f;
    MotifNote note;
    note.time = std::isfinite(pitch.time) ? pitch.time : 0;
    note.x = header + static_cast<float>(inRow) * kMeasureWidth + 0.3f + offset;
    const float stepZ = kStaffBottom - (pitch.step - 2.f) * kStaffGap * 0.5f;
    note.z = static_cast<float>(row) * kRowDistance + stepZ;
    return note;
}

Vec3 MotifBallAt(const std::vector<MotifNote>& notes, double timeSeconds) {
    Vec3 out;
    out.y = kBallRadius;
    if (notes.empty() || !std::isfinite(timeSeconds)) {
        out.x = 0.6f;
        out.y = kBallRadius + 0.6f;
        out.z = kStaffTop;
        return out;
    }
    int low = 0;
    int high = static_cast<int>(notes.size());
    while (low < high) {
        const int middle = (low + high) >> 1;
        if (notes[static_cast<std::size_t>(middle)].time <= timeSeconds) low = middle + 1;
        else high = middle;
    }
    const int index = low - 1;
    if (index < 0 || index >= static_cast<int>(notes.size()) - 1) {
        const MotifNote& note = index < 0 ? notes.front() : notes.back();
        out.x = note.x;
        out.z = note.z;
        out.y = kBallRadius + (index < 0 ? 0.6f : 0.f);
        return out;
    }
    const MotifNote& from = notes[static_cast<std::size_t>(index)];
    const MotifNote& to = notes[static_cast<std::size_t>(index + 1)];
    const double hop = std::min(static_cast<double>(kHopSeconds), to.time - from.time);
    if (!(hop > 0)) {
        out.x = from.x;
        out.z = from.z;
        return out;
    }
    const float progress = Clamp(static_cast<float>((timeSeconds - (to.time - hop)) / hop), 0.f, 1.f);
    const float along = Smooth(progress);
    const float dx = to.x - from.x;
    const float dz = to.z - from.z;
    const float distance = std::sqrt(dx * dx + dz * dz);
    const float height = Clamp(0.3f + distance * 0.22f, 0.3f, 2.4f);
    out.x = from.x + dx * along;
    out.z = from.z + dz * along;
    out.y = kBallRadius + height * 4.f * along * (1.f - along);
    return out;
}

void VisualizerEngine::SetMode(VisualizerMode mode) {
    if (mode_ == mode) return;
    mode_ = mode;
    simsReady_ = false;
    instances_.clear();
}

void VisualizerEngine::SetMotifNotes(std::vector<MotifNote> notes) {
    std::stable_sort(notes.begin(), notes.end(),
        [](const MotifNote& left, const MotifNote& right) { return left.time < right.time; });
    motifNotes_ = std::move(notes);
}

void VisualizerEngine::StepParticles(float dtSeconds) {
    if (!simsReady_ || static_cast<int>(sims_.size()) != kVisualizerParticleCount) {
        sims_.assign(static_cast<std::size_t>(kVisualizerParticleCount), {});
        for (int index = 0; index < kVisualizerParticleCount; ++index) {
            Sim& sim = sims_[static_cast<std::size_t>(index)];
            const std::uint32_t hash = Mix(static_cast<std::uint32_t>(index) * 747796405u + 1u);
            sim.seed = Unit(hash);
            sim.x = (sim.seed - 0.5f) * 1.8f;
            sim.y = (Unit(hash >> 8) - 0.5f) * 1.2f;
            sim.z = (Unit(hash >> 16) - 0.5f) * 0.4f;
            sim.vx = (sim.seed - 0.5f) * 0.12f;
            sim.life = 0.4f + sim.seed;
        }
        simsReady_ = true;
    }
    instances_.clear();
    instances_.reserve(static_cast<std::size_t>(kVisualizerParticleCount));
    for (int index = 0; index < kVisualizerParticleCount; ++index) {
        Sim& sim = sims_[static_cast<std::size_t>(index)];
        const int bin = index % static_cast<int>(kMusicAnalysisBins);
        const float drive = spectrum_.bins[bin];
        sim.vy = 0.12f + drive * (0.85f + spectrum_.beat);
        sim.life -= dtSeconds;
        if (sim.life <= 0.f || sim.y > 1.35f) {
            sim.y = -1.05f;
            sim.life = 0.8f + sim.seed * 1.4f;
        }
        sim.y += sim.vy * dtSeconds;
        sim.x += sim.vx * dtSeconds;
        const float hue = sim.seed;
        instances_.push_back(MakeInstance(sim.x, sim.y, sim.z, 0.025f + drive * 0.06f + spectrum_.beat * 0.02f,
            0.45f + hue * 0.4f, 0.55f + drive * 0.3f, 0.95f, 0.35f + drive * 0.55f, sim.seed));
    }
}

void VisualizerEngine::StepField(double timeSeconds) {
    const int count = mode_ == VisualizerMode::StarRiver ? kVisualizerStarCount : kVisualizerLumiereCount;
    const float time = static_cast<float>(std::isfinite(timeSeconds) ? timeSeconds : 0);
    instances_.clear();
    instances_.reserve(static_cast<std::size_t>(count));
    for (int index = 0; index < count; ++index) {
        const std::uint32_t hash = Mix(static_cast<std::uint32_t>(index) * 0x9e3779b9u + 17u);
        const float seed = Unit(hash);
        if (mode_ == VisualizerMode::StarRiver) {
            const float lane = (static_cast<float>(index) + 0.5f) / static_cast<float>(count);
            float x = 0, y = 0, z = 0, alpha = 0.4f;
            if (lane < 0.75f) {
                const float band = lane / 0.75f;
                const float angle = band * 6.2f + time * (0.12f + spectrum_.bass * 0.35f) + seed * kPi * 2.f;
                const float radius = 1.8f + band * 5.5f + spectrum_.mid * 0.6f;
                x = std::cos(angle) * radius;
                z = std::sin(angle) * radius * 0.55f;
                y = std::sin(angle * 2.f + time * 0.7f) * (0.35f + spectrum_.treble) + (band - 0.5f) * 3.2f;
                alpha = 0.28f + spectrum_.beat * 0.35f + spectrum_.treble * 0.2f;
            } else {
                const float drift = std::fmod(seed + time * (0.02f + spectrum_.energy * 0.05f), 1.f);
                x = (drift - 0.5f) * 14.f;
                y = (seed - 0.5f) * 8.f + std::sin(time * 0.3f + seed * 8.f) * 0.4f;
                z = -6.f + seed * 10.f;
                alpha = 0.2f + spectrum_.treble * 0.45f;
            }
            instances_.push_back(MakeInstance(x, y, z, 0.04f + spectrum_.beat * 0.03f,
                0.55f + seed * 0.2f, 0.75f, 1.f, Clamp01(alpha), seed));
        } else {
            const int band = index % 5;
            const float drive = band == 0 ? spectrum_.bass : band == 1 ? spectrum_.lowMid :
                band == 2 ? spectrum_.mid : band == 3 ? spectrum_.vocal : spectrum_.treble;
            const float speed = 0.08f + spectrum_.energy * 0.22f + drive * 0.08f;
            const float phase = std::fmod(seed + time * speed + static_cast<float>(band) * 0.07f, 1.f);
            const float x = (phase - 0.5f) * 2.4f;
            const float y = (static_cast<float>(band) - 2.f) * 0.22f;
            const float z = (seed - 0.5f) * 0.15f;
            instances_.push_back(MakeInstance(x, y, z, 0.05f + drive * 0.12f,
                0.35f + drive * 0.4f, 0.65f + spectrum_.vocal * 0.2f, 1.f, 0.18f + drive * 0.75f, seed));
        }
    }
}

void VisualizerEngine::StepMotif(double timeSeconds) {
    instances_.clear();
    const double time = std::isfinite(timeSeconds) ? timeSeconds : 0;
    const int limit = std::max(0, kVisualizerMotifCapacity - 1);
    int begin = 0;
    if (static_cast<int>(motifNotes_.size()) > limit) {
        begin = static_cast<int>(motifNotes_.size()) - limit;
        for (int index = 0; index < static_cast<int>(motifNotes_.size()); ++index) {
            if (motifNotes_[static_cast<std::size_t>(index)].time > time) {
                begin = std::max(0, index - limit / 2);
                break;
            }
        }
        if (begin + limit > static_cast<int>(motifNotes_.size())) {
            begin = static_cast<int>(motifNotes_.size()) - limit;
        }
    }
    const int end = std::min(static_cast<int>(motifNotes_.size()), begin + limit);
    for (int index = begin; index < end; ++index) {
        const MotifNote& note = motifNotes_[static_cast<std::size_t>(index)];
        const double age = time - note.time;
        const bool lit = age >= 0 && age <= 4.5;
        instances_.push_back(MakeInstance(note.x, kBallRadius, note.z, lit ? 0.09f : 0.06f,
            lit ? 0.95f : 0.25f, lit ? 0.85f : 0.25f, lit ? 0.55f : 0.3f, lit ? 1.f : 0.35f,
            static_cast<float>(index)));
    }
    const Vec3 ball = MotifBallAt(motifNotes_, time);
    instances_.push_back(MakeInstance(ball.x, ball.y, ball.z, 0.12f, 1.f, 0.95f, 0.8f, 1.f, -1.f));
}

void VisualizerEngine::Update(const AudioAnalysis& analysis, double timeSeconds, float dtSeconds) {
    if (!std::isfinite(dtSeconds) || dtSeconds < 0.f) dtSeconds = 0.f;
    spectrum_ = smoother_.Update(analysis, dtSeconds);
    if (mode_ == VisualizerMode::Particles) StepParticles(dtSeconds);
    else if (mode_ == VisualizerMode::Motif) StepMotif(timeSeconds);
    else StepField(timeSeconds);
}

void Lyrics3DLayout::SetLines(const std::vector<LyricLine>& lines, bool showTranslation) {
    lines_.clear();
    lines_.reserve(lines.size());
    showTranslation_ = showTranslation;
    float cursor = 0;
    bool haveCursor = false;
    for (const LyricLine& line : lines) {
        Timing timing;
        timing.start = std::isfinite(line.startTime) ? line.startTime : 0;
        timing.end = std::isfinite(line.endTime) ? line.endTime : timing.start;
        timing.translation = showTranslation && !line.translation.empty();
        if (!haveCursor) {
            timing.virtualIndex = 0;
            haveCursor = true;
        } else {
            const bool gap = showTranslation && (lines_.back().translation || timing.translation);
            cursor += gap ? TranslatedSlot() : ContextSlot();
            timing.virtualIndex = cursor;
        }
        lines_.push_back(timing);
    }
    poses_.assign(lines_.size(), {});
    placements_.clear();
    scroll_ = 0;
    target_ = 0;
    active_ = -1;
}

void Lyrics3DLayout::Update(double timeSeconds, int activeLineIndex, float dtSeconds) {
    placements_.clear();
    if (lines_.empty()) {
        active_ = -1;
        return;
    }
    if (!std::isfinite(timeSeconds)) timeSeconds = 0;
    if (!std::isfinite(dtSeconds) || dtSeconds < 0.f) dtSeconds = 0.f;
    dtSeconds = std::min(dtSeconds, 0.08f);
    if (activeLineIndex >= 0) active_ = std::clamp(activeLineIndex, 0, static_cast<int>(lines_.size()) - 1);
    else if (active_ < 0) active_ = 0;
    else active_ = std::clamp(active_, 0, static_cast<int>(lines_.size()) - 1);
    target_ = lines_[static_cast<std::size_t>(active_)].virtualIndex;
    scroll_ = EaseTrack(scroll_, target_, dtSeconds);
    const float gain = 1.f - std::pow(1.f - 0.16f, std::max(dtSeconds, 0.f) * 60.f);
    const int start = std::max(0, active_ - kMeshBuffer);
    const int end = std::min(static_cast<int>(lines_.size()) - 1, active_ + kMeshBuffer);
    for (int index = start; index <= end; ++index) {
        const Timing& timing = lines_[static_cast<std::size_t>(index)];
        const double span = std::max(1e-3, timing.end - timing.start);
        float karaoke = static_cast<float>((timeSeconds - timing.start) / span);
        karaoke = Clamp01(karaoke);
        LyricPlacement target = FrameAt(timing.virtualIndex - scroll_, karaoke, static_cast<float>(index - active_));
        target.lineIndex = index;
        if (index == active_) {
            target.scale = 1.f;
            target.opacity = 1.f;
        }
        target.glow = GlowFor(target.opacity, index == active_, false);
        target.karaoke = karaoke;
        Pose& pose = poses_[static_cast<std::size_t>(index)];
        LyricPlacement visual = target;
        if (pose.seen && dtSeconds > 0.f) {
            visual.x = pose.x;
            visual.y = pose.y;
            visual.z = pose.z;
            visual.scale = pose.scale;
            visual.opacity = pose.opacity;
            visual.glow = pose.glow;
            LerpPose(visual, target, gain);
            visual.karaoke = karaoke;
            visual.lineIndex = index;
        }
        pose.seen = true;
        pose.x = visual.x;
        pose.y = visual.y;
        pose.z = visual.z;
        pose.scale = visual.scale;
        pose.opacity = visual.opacity;
        pose.glow = visual.glow;
        placements_.push_back(visual);
        if (!timing.translation) continue;
        LyricPlacement translation;
        translation.lineIndex = index;
        translation.translation = true;
        translation.x = visual.x;
        translation.y = visual.y + TranslationDrop();
        translation.z = visual.z + 0.015f;
        const bool current = index == active_;
        const bool completed = index < active_;
        translation.scale = 0.65f * (current ? 1.08f : 0.92f) * visual.scale;
        if (current) translation.opacity = 0.94f;
        else if (completed) translation.opacity = Clamp(visual.opacity * 0.9f, 0.6f, 0.76f);
        else translation.opacity = Clamp(visual.opacity * 0.62f, 0.24f, 0.6f);
        translation.karaoke = karaoke;
        translation.glow = GlowFor(translation.opacity, current, true);
        placements_.push_back(translation);
    }
}

}  // namespace lume::music

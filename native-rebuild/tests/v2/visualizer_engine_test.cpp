#include "core/music/visualizer_engine.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

namespace {
int g_failures = 0;

void Expect(bool value, const char* message) {
    if (!value) {
        std::cerr << "FAIL: " << message << '\n';
        ++g_failures;
    }
}

bool FiniteInstance(const lume::music::ParticleInstance& instance) {
    return std::isfinite(instance.x) && std::isfinite(instance.y) && std::isfinite(instance.z) &&
        std::isfinite(instance.size) && std::isfinite(instance.a) && instance.a >= 0.f && instance.a <= 1.f;
}

lume::music::AudioAnalysis Loud() {
    lume::music::AudioAnalysis analysis;
    analysis.energy = 1;
    analysis.bins.fill(1);
    return analysis;
}

const lume::music::LyricPlacement* FindLine(const std::vector<lume::music::LyricPlacement>& rows, int index, bool translation) {
    for (const auto& row : rows) {
        if (row.lineIndex == index && row.translation == translation) return &row;
    }
    return nullptr;
}

void TestSpectrum() {
    lume::music::SpectrumSmoother smoother;
    lume::music::AudioAnalysis silence;
    const auto quiet = smoother.Update(silence, 0.05f);
    Expect(quiet.energy == 0.f && quiet.beat == 0.f, "silence stays silent");
    smoother.Reset();
    const auto first = smoother.Update(Loud(), 0.05f);
    Expect(first.energy > 0.2f && first.energy < 1.f, "energy approaches a loud frame");
    Expect(first.beat > 0.2f, "an onset raises the beat envelope");
    Expect(first.bass > 0.3f && first.treble > 0.3f, "full bins start filling every band");
    float peak = first.beat;
    lume::music::SpectrumFrame held = first;
    for (int step = 0; step < 40; ++step) held = smoother.Update(Loud(), 0.05f);
    Expect(held.beat < peak, "the beat envelope decays while energy holds");
    Expect(held.energy > 0.8f && held.bass > 0.9f && held.treble > 0.9f, "held spectrum settles near the target");
    lume::music::AudioAnalysis broken;
    broken.energy = std::nan("");
    broken.bins[0] = std::numeric_limits<double>::infinity();
    const auto safe = smoother.Update(broken, std::nanf(""));
    Expect(std::isfinite(safe.energy) && std::isfinite(safe.bins[0]) && std::isfinite(safe.beat),
        "non-finite analysis does not poison the smoother");
}

void TestMotif() {
    lume::music::MotifPitch pitch;
    pitch.beat = 0;
    pitch.time = 0;
    pitch.step = 4;
    const auto placed = lume::music::PlaceMotifNote(pitch, 0, 0);
    Expect(std::fabs(placed.x - 1.85f) < 1e-4f, "the first motif note keeps the staff header");
    Expect(std::fabs(placed.z - 1.18f) < 1e-4f, "step 4 sits on the expected staff line");
    std::vector<lume::music::MotifNote> notes(2);
    notes[0].time = 0;
    notes[0].x = 0;
    notes[1].time = 1;
    notes[1].x = 2;
    const auto resting = lume::music::MotifBallAt(notes, 0.2);
    Expect(std::fabs(resting.x) < 1e-4f && std::fabs(resting.y - 0.085f) < 1e-4f, "the ball rests until the hop window");
    const auto hopping = lume::music::MotifBallAt(notes, 0.725);
    Expect(hopping.y > resting.y + 0.4f && hopping.x > 0.4f && hopping.x < 1.6f, "the hop rises between the notes");
}

float MeanSize(const lume::music::VisualizerEngine& engine) {
    float sum = 0;
    for (const auto& instance : engine.Instances()) sum += instance.size;
    return engine.Instances().empty() ? 0.f : sum / static_cast<float>(engine.Instances().size());
}

void TestModes() {
    lume::music::VisualizerEngine quietEngine;
    lume::music::VisualizerEngine loudEngine;
    lume::music::AudioAnalysis silence;
    const auto loud = Loud();
    for (int step = 0; step < 90; ++step) {
        quietEngine.Update(silence, step * 0.016, 0.016f);
        loudEngine.Update(loud, step * 0.016, 0.016f);
    }
    Expect(loudEngine.Instances().size() == static_cast<std::size_t>(lume::music::kVisualizerParticleCount),
        "particle mode keeps a fixed instance count");
    Expect(MeanSize(loudEngine) > MeanSize(quietEngine) + 0.02f, "loud bins enlarge the particle field");
    bool finite = true;
    for (const auto& instance : loudEngine.Instances()) finite = finite && FiniteInstance(instance);
    Expect(finite, "particle instances stay finite");

    loudEngine.SetMode(lume::music::VisualizerMode::StarRiver);
    loudEngine.Update(loud, 0.0, 0.f);
    const float starX = loudEngine.Instances().empty() ? 0.f : loudEngine.Instances().front().x;
    const auto starCount = loudEngine.Instances().size();
    loudEngine.Update(loud, 0.0, 0.f);
    Expect(starCount == static_cast<std::size_t>(lume::music::kVisualizerStarCount), "star river has a fixed count");
    Expect(!loudEngine.Instances().empty() && starX == loudEngine.Instances().front().x,
        "star river is deterministic in time");
    loudEngine.Update(loud, 1.5, 0.f);
    Expect(starX != loudEngine.Instances().front().x, "star river moves with the clock");

    lume::music::VisualizerEngine glow;
    glow.SetMode(lume::music::VisualizerMode::Lumiere);
    lume::music::VisualizerEngine dim;
    dim.SetMode(lume::music::VisualizerMode::Lumiere);
    for (int step = 0; step < 40; ++step) {
        glow.Update(loud, step * 0.02, 0.02f);
        dim.Update(silence, step * 0.02, 0.02f);
    }
    float glowAlpha = 0, dimAlpha = 0;
    for (const auto& instance : glow.Instances()) glowAlpha += instance.a;
    for (const auto& instance : dim.Instances()) dimAlpha += instance.a;
    Expect(glow.Instances().size() == static_cast<std::size_t>(lume::music::kVisualizerLumiereCount),
        "lumiere keeps one streak per slot");
    Expect(glowAlpha > dimAlpha + 5.f, "lumiere brightens with the spectrum");

    std::vector<lume::music::MotifNote> notes(2);
    notes[1].time = 1;
    notes[1].x = 2;
    lume::music::VisualizerEngine motif;
    motif.SetMode(lume::music::VisualizerMode::Motif);
    motif.SetMotifNotes(notes);
    motif.Update(silence, 0.725, 0.016f);
    Expect(motif.Instances().size() == 3, "motif emits both notes and the playhead");
    const auto& head = motif.Instances().back();
    Expect(head.seed < 0.f && head.y > 0.4f, "the motif playhead is the hopping ball");
}

void TestLyrics() {
    std::vector<lume::music::LyricLine> lines(5);
    for (int index = 0; index < 5; ++index) {
        lines[static_cast<std::size_t>(index)].startTime = index;
        lines[static_cast<std::size_t>(index)].endTime = index + 1;
        lines[static_cast<std::size_t>(index)].fullText = "line";
    }
    lines[2].translation = "translation";
    lume::music::Lyrics3DLayout layout;
    layout.SetLines(lines, true);
    layout.Update(0.0, 0, 1.f / 60.f);
    const auto* opening = FindLine(layout.Placements(), 0, false);
    Expect(opening && opening->opacity == 1.f && std::fabs(opening->y) < 1e-4f, "the active line opens at the origin");
    layout.Update(0.0, 2, 1.f / 60.f);
    Expect(layout.TrackOffset() > 0.f && layout.TrackOffset() < layout.TrackTarget(),
        "the lyric track eases toward the new line");
    for (int step = 0; step < 180; ++step) layout.Update(2.5, 2, 1.f / 60.f);
    const auto* active = FindLine(layout.Placements(), 2, false);
    const auto* previous = FindLine(layout.Placements(), 1, false);
    const auto* translation = FindLine(layout.Placements(), 2, true);
    Expect(active && std::fabs(active->y) < 0.05f && active->opacity > 0.95f, "the active line settles on the camera");
    Expect(previous && previous->y > active->y + 0.2f, "the previous line stays above the active line");
    Expect(translation && translation->y < active->y, "a translation sits under its primary line");
    Expect(active && std::fabs(active->karaoke - 0.5f) < 1e-3f, "karaoke follows the line clock");
    Expect(std::fabs(layout.TrackOffset() - layout.TrackTarget()) < 1e-3f, "the track reaches its target");
}

}  // namespace

int RunVisualizerEngineTests() {
    g_failures = 0;
    TestSpectrum();
    TestMotif();
    TestModes();
    TestLyrics();
    return g_failures == 0 ? 0 : 1;
}

#ifdef LUME_VISUALIZER_STANDALONE
int main() {
    const int result = RunVisualizerEngineTests();
    if (result == 0) std::cout << "visualizer-engine tests passed\n";
    return result;
}
#endif

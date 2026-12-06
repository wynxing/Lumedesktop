// Original SM 5.0 shaders for the native visualizer host.
// Compile with D3DCompile, shader model vs_5_0 / ps_5_0.
// Entry points: ParticlesVs, ParticlesPs, StarRiverVs, StarRiverPs,
// LumiereVs, LumierePs, MotifVs, MotifPs, LyricsVs, LyricsPs.
// Instance data matches lume::music::ParticleInstance packed as Particle.
// This file does not include or transcribe the vendored WebGL shaders.

cbuffer VisualizerFrame : register(b0) {
    row_major float4x4 viewProjection;
    float4 timeEnergyBeatBass;   // time, energy, beat, bass
    float4 midTrebleViewport;    // mid, treble, width, height
    float4 tint;                 // rgb multiplier, alpha scale
};

struct Particle {
    float4 positionSize;
    float4 color;
    float4 aux; // x = seed, y = karaoke, z = translation flag, w unused
};

StructuredBuffer<Particle> Particles : register(t0);

struct VsIn {
    uint vertexId : SV_VertexID;
    uint instanceId : SV_InstanceID;
};

struct VsOut {
    float4 clip : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
    float karaoke : TEXCOORD1;
};

static const float2 kQuad[6] = {
    float2(-1.0, -1.0), float2(1.0, -1.0), float2(1.0, 1.0),
    float2(-1.0, -1.0), float2(1.0, 1.0), float2(-1.0, 1.0)
};

float Hash11(uint value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return float(value & 0x00ffffffu) / float(0x00ffffffu);
}

float4 Billboard(float3 world, float size, float2 corner) {
    float4 clip = mul(float4(world, 1.0), viewProjection);
    float2 viewport = max(midTrebleViewport.zw, float2(1.0, 1.0));
    float2 offset = corner * size * 2.0 / viewport;
    clip.xy += offset * clip.w;
    return clip;
}

VsOut ShadeParticle(float3 world, float size, float4 color, float karaoke, VsIn input) {
    VsOut output;
    float2 corner = kQuad[input.vertexId % 6];
    output.clip = Billboard(world, size, corner);
    output.uv = corner * 0.5 + 0.5;
    output.color = float4(color.rgb * tint.rgb, saturate(color.a * tint.a));
    output.karaoke = karaoke;
    return output;
}

VsOut ParticlesVs(VsIn input) {
    Particle particle = Particles[input.instanceId];
    return ShadeParticle(particle.positionSize.xyz, particle.positionSize.w, particle.color, particle.aux.y, input);
}

float4 SoftPoint(VsOut input) : SV_Target {
    float2 centered = input.uv * 2.0 - 1.0;
    float radius = length(centered);
    float alpha = input.color.a * (1.0 - smoothstep(0.65, 1.0, radius));
    if (alpha < 0.02) discard;
    return float4(input.color.rgb, alpha);
}

float4 ParticlesPs(VsOut input) : SV_Target { return SoftPoint(input); }

VsOut StarRiverVs(VsIn input) {
    float time = timeEnergyBeatBass.x;
    float beat = timeEnergyBeatBass.z;
    float bass = timeEnergyBeatBass.w;
    float mid = midTrebleViewport.x;
    float treble = midTrebleViewport.y;
    const uint count = 160;
    float lane = (float(input.instanceId) + 0.5) / float(count);
    float seed = Hash11(input.instanceId * 0x9e3779b9u + 17u);
    float3 world = 0.0;
    float alpha = 0.4;
    if (lane < 0.75) {
        float band = lane / 0.75;
        float angle = band * 6.2 + time * (0.12 + bass * 0.35) + seed * 6.2831853;
        float radius = 1.8 + band * 5.5 + mid * 0.6;
        world.x = cos(angle) * radius;
        world.z = sin(angle) * radius * 0.55;
        world.y = sin(angle * 2.0 + time * 0.7) * (0.35 + treble) + (band - 0.5) * 3.2;
        alpha = 0.28 + beat * 0.35 + treble * 0.2;
    } else {
        float drift = frac(seed + time * (0.02 + timeEnergyBeatBass.y * 0.05));
        world.x = (drift - 0.5) * 14.0;
        world.y = (seed - 0.5) * 8.0 + sin(time * 0.3 + seed * 8.0) * 0.4;
        world.z = -6.0 + seed * 10.0;
        alpha = 0.2 + treble * 0.45;
    }
    float4 color = float4(0.55 + seed * 0.2, 0.75, 1.0, saturate(alpha));
    return ShadeParticle(world, 0.04 + beat * 0.03, color, 0.0, input);
}

float4 StarRiverPs(VsOut input) : SV_Target { return SoftPoint(input); }

VsOut LumiereVs(VsIn input) {
    Particle particle = Particles[input.instanceId];
    float time = timeEnergyBeatBass.x;
    float energy = timeEnergyBeatBass.y;
    float seed = particle.aux.x;
    float phase = frac(seed + time * (0.08 + energy * 0.22));
    float3 world = particle.positionSize.xyz;
    world.x = (phase - 0.5) * 2.4;
    float4 color = particle.color;
    color.a *= 0.65 + 0.35 * abs(sin(time * 1.7 + seed * 9.0));
    return ShadeParticle(world, particle.positionSize.w, color, 0.0, input);
}

float4 LumierePs(VsOut input) : SV_Target {
    float2 centered = input.uv * 2.0 - 1.0;
    float streak = exp(-centered.y * centered.y * 8.0) * saturate(1.0 - abs(centered.x));
    float alpha = input.color.a * streak;
    if (alpha < 0.02) discard;
    return float4(input.color.rgb * (0.7 + streak), alpha);
}

VsOut MotifVs(VsIn input) {
    Particle particle = Particles[input.instanceId];
    return ShadeParticle(particle.positionSize.xyz, particle.positionSize.w, particle.color, 0.0, input);
}

float4 MotifPs(VsOut input) : SV_Target {
    float2 centered = input.uv * 2.0 - 1.0;
    float head = length(centered);
    float alpha = input.color.a * (1.0 - smoothstep(0.72, 1.0, head));
    if (alpha < 0.02) discard;
    float core = saturate(1.0 - head * 1.4);
    return float4(lerp(input.color.rgb, float3(1.0, 0.98, 0.92), core * 0.45), alpha);
}

VsOut LyricsVs(VsIn input) {
    Particle particle = Particles[input.instanceId];
    float3 world = particle.positionSize.xyz;
    float scale = max(particle.positionSize.w, 0.001);
    return ShadeParticle(world, scale, particle.color, particle.aux.y, input);
}

float4 LyricsPs(VsOut input) : SV_Target {
    float fill = step(input.uv.x, saturate(input.karaoke));
    float3 base = input.color.rgb * 0.55;
    float3 sung = lerp(base, input.color.rgb, fill);
    float alpha = input.color.a;
    if (alpha < 0.01) discard;
    return float4(sung, alpha);
}

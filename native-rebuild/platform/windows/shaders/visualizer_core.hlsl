// Original SM 5.0 shaders for the native visualizer host.
// Precompiled at build time with D3DCompile (vs_5_0 / ps_5_0).
// Entry points: ParticlesVs, ParticlesPs, StarRiverVs, StarRiverPs,
// LumiereVs, LumierePs, MotifVs, MotifPs, LyricsVs, LyricsPs.
// Outputs premultiplied alpha for DXGI_ALPHA_MODE_PREMULTIPLIED compositing.

cbuffer VisualizerFrame : register(b0) {
    row_major float4x4 viewProjection;
    float4 timeEnergyBeatBass;   // time, energy, beat, bass
    float4 midTrebleViewport;    // mid, treble, width, height
    float4 tint;                 // rgb multiplier, alpha scale
    float4 worldTransform;       // xyz camera focus offset, w world scale
};

struct Particle {
    float4 positionSize;
    float4 color;
    float4 aux; // x = seed, y = karaoke, z = translation flag, w unused
};

struct GlyphInstance {
    float4 worldAnchorScale;     // xyz = 3D lyric anchor, w = line scale
    float4 localOffsetSize;      // xy = center offset in world units, zw = half width/height
    float4 uvRect;               // xy = atlas uv min, zw = atlas uv max
    float4 color;                // base rgba (opacity baked into alpha)
    float4 karaokeColorSpan;     // rgb = karaoke fill color, a = glow boost
    float4 lineSpan;             // x = lineT0 [0..1], y = lineT1 [0..1], z = karaoke [0..1], w = activeWeight
};

StructuredBuffer<Particle> Particles : register(t0);
StructuredBuffer<GlyphInstance> Glyphs : register(t1);
Texture2D<float> GlyphAtlas : register(t2);
SamplerState AtlasSampler : register(s0);

struct VsIn {
    uint vertexId : SV_VertexID;
    uint instanceId : SV_InstanceID;
};

struct VsOut {
    float4 clip : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
    float4 karaokeColor : COLOR1;
    float3 karaokeData : TEXCOORD1; // x = lineT, y = karaoke, z = glow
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

float4 PerspectiveBillboard(float3 world, float size, float2 corner) {
    float3 shifted = (world - worldTransform.xyz) * max(worldTransform.w, 0.01);
    shifted.xy += corner * (size * max(worldTransform.w, 0.01));
    return mul(float4(shifted, 1.0), viewProjection);
}

VsOut ShadeParticle(float3 world, float size, float4 color, float karaoke, VsIn input) {
    VsOut output;
    float2 corner = kQuad[input.vertexId % 6];
    output.clip = PerspectiveBillboard(world, size, corner);
    output.uv = corner * 0.5 + 0.5;
    output.color = float4(color.rgb * tint.rgb, saturate(color.a * tint.a));
    output.karaokeColor = output.color;
    output.karaokeData = float3(0.0, karaoke, 0.0);
    return output;
}

VsOut ParticlesVs(VsIn input) {
    Particle particle = Particles[input.instanceId];
    float3 world = float3(particle.positionSize.x * 5.2, particle.positionSize.y * 3.1, particle.positionSize.z * 2.5);
    return ShadeParticle(world, particle.positionSize.w * 2.8, particle.color, particle.aux.y, input);
}

float4 SoftPoint(VsOut input) : SV_Target {
    float2 centered = input.uv * 2.0 - 1.0;
    float radius = length(centered);
    float alpha = input.color.a * (1.0 - smoothstep(0.45, 1.0, radius));
    if (alpha < 0.01) discard;
    return float4(input.color.rgb * alpha, alpha);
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
        world.z = -4.0 + seed * 7.0;
        alpha = 0.2 + treble * 0.45;
    }
    float4 color = float4(0.55 + seed * 0.2, 0.75, 1.0, saturate(alpha));
    return ShadeParticle(world, 0.065 + beat * 0.045, color, 0.0, input);
}

float4 StarRiverPs(VsOut input) : SV_Target { return SoftPoint(input); }

VsOut LumiereVs(VsIn input) {
    Particle particle = Particles[input.instanceId];
    float time = timeEnergyBeatBass.x;
    float energy = timeEnergyBeatBass.y;
    float seed = particle.aux.x;
    float phase = frac(seed + time * (0.08 + energy * 0.22));
    float3 world = float3((phase - 0.5) * 10.5, particle.positionSize.y * 3.0, particle.positionSize.z * 2.5);
    float4 color = particle.color;
    color.a *= 0.65 + 0.35 * abs(sin(time * 1.7 + seed * 9.0));
    return ShadeParticle(world, particle.positionSize.w * 3.2, color, 0.0, input);
}

float4 LumierePs(VsOut input) : SV_Target {
    float2 centered = input.uv * 2.0 - 1.0;
    float streak = exp(-centered.y * centered.y * 7.0) * saturate(1.0 - abs(centered.x));
    float alpha = input.color.a * streak;
    if (alpha < 0.01) discard;
    float3 rgb = input.color.rgb * (0.75 + streak * 0.6);
    return float4(rgb * alpha, alpha);
}

VsOut MotifVs(VsIn input) {
    Particle particle = Particles[input.instanceId];
    float3 world = float3(particle.positionSize.x, particle.positionSize.y, particle.positionSize.z * 0.45);
    return ShadeParticle(world, particle.positionSize.w * 2.2, particle.color, 0.0, input);
}

float4 MotifPs(VsOut input) : SV_Target {
    float2 centered = input.uv * 2.0 - 1.0;
    float head = length(centered);
    float alpha = input.color.a * (1.0 - smoothstep(0.68, 1.0, head));
    if (alpha < 0.01) discard;
    float core = saturate(1.0 - head * 1.4);
    float3 rgb = lerp(input.color.rgb, float3(1.0, 0.98, 0.92), core * 0.45);
    return float4(rgb * alpha, alpha);
}

VsOut LyricsVs(VsIn input) {
    VsOut output;
    GlyphInstance glyph = Glyphs[input.instanceId];
    float2 corner = kQuad[input.vertexId % 6];
    float scale = max(glyph.worldAnchorScale.w, 0.01);
    float2 offset = glyph.localOffsetSize.xy * scale + corner * glyph.localOffsetSize.zw * scale;
    // Subtle cylindrical Z bow across the line width for 3D cinema depth.
    float bowZ = -0.012 * (offset.x * offset.x);
    float3 world = glyph.worldAnchorScale.xyz + float3(offset, bowZ);
    output.clip = mul(float4(world, 1.0), viewProjection);

    // Quad corner (-1..1, +Y up) maps onto top-down atlas UVs (v0 top, v1 bottom).
    float2 uv01 = float2(corner.x * 0.5 + 0.5, 0.5 - corner.y * 0.5);
    output.uv = lerp(glyph.uvRect.xy, glyph.uvRect.zw, uv01);
    output.color = float4(glyph.color.rgb, saturate(glyph.color.a));
    output.karaokeColor = float4(glyph.karaokeColorSpan.rgb, 1.0);
    float lineT = lerp(glyph.lineSpan.x, glyph.lineSpan.y, uv01.x);
    output.karaokeData = float3(lineT, glyph.lineSpan.z, glyph.karaokeColorSpan.w);
    return output;
}

float4 LyricsPs(VsOut input) : SV_Target {
    float mask = GlyphAtlas.Sample(AtlasSampler, input.uv);
    float alpha = input.color.a * mask;
    if (alpha < 0.005) discard;
    float progress = saturate(input.karaokeData.y);
    float fill = 1.0 - smoothstep(progress - 0.015, progress + 0.015, input.karaokeData.x);
    float3 baseRgb = input.color.rgb * (0.58 + 0.25 * input.karaokeData.z);
    float3 sungRgb = input.karaokeColor.rgb * (1.0 + 0.35 * input.karaokeData.z);
    float3 rgb = lerp(baseRgb, sungRgb, fill);
    return float4(rgb * alpha, alpha);
}

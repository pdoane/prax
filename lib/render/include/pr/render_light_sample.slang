// The sampling of a light set's lights by a tracer: a point of a light's source for a point of a surface, with the
// density of its direction, and the density with which a ray that meets a light's surface would have been chosen. A
// path tracer's next-event estimation and a renderer's traced shadows choose the same points by these functions, so a
// shadow that a renderer traces is the one that the path tracer integrates.
//
// - A punctual light is sampled at its position, and a directional light over the cone of its angular size. No ray
//   meets either, so either has a density of zero.
// - A rectangle and a disk are sampled evenly over their area, a cylinder over its side, and a sphere over the cone
//   that it fills. A ray meets each of them from the side that it emits toward.
//
// The file declares no slots.

#pragma once

#include "pr/render_lobes.slang"
#include "pr/render_records.h"

// A sample of a light for a point: the unit direction toward it, the distance to it, and what multiplies a scattering
// value toward that direction. That is the light's radiance over the density of the sample for a light of an area, and
// the irradiance on a plane that faces the light for a punctual or a directional light. `pdf` is the density per unit
// solid angle, which is zero for a light that no ray meets. A sample that is not `valid` adds no light.
struct RenderLightSample {
    float3 toLight;
    float distance;
    float3 light;
    float pdf;
    bool valid;
};

RenderLightSample renderLightNoSample() {
    RenderLightSample sample;
    sample.toLight = float3(0, 0, 1);
    sample.distance = 0;
    sample.light = float3(0, 0, 0);
    sample.pdf = 0;
    sample.valid = false;
    return sample;
}

// Returns a point of the unit disc for two numbers from 0 to 1, evenly by area (Shirley and Chiu's concentric map).
float2 renderSampleDisc(float2 u) {
    float2 p = u * 2 - 1;
    if (p.x == 0 && p.y == 0)
        return float2(0, 0);
    float r;
    float phi;
    if (abs(p.x) > abs(p.y)) {
        r = p.x;
        phi = (kRenderPi / 4) * (p.y / p.x);
    } else {
        r = p.y;
        phi = kRenderPi / 2 - (kRenderPi / 4) * (p.x / p.y);
    }
    return r * float2(cos(phi), sin(phi));
}

// Returns the density per unit solid angle at a point of a point on a surface of the area `area`, at `distance` and at
// the cosine `cosine` of the surface's normal to the direction toward that point.
float renderLightAreaPdf(float area, float distance, float cosine) {
    return cosine > 0 ? distance * distance / (area * cosine) : 0;
}

// Returns the irradiance that a punctual light gives a plane that faces it at a point, and writes the unit direction
// from the point toward the light. A point or spot light falls off with the square of the distance, reaches zero at its
// range, and a spot light falls off from its inner cone to its outer one, as glTF's KHR_lights_punctual defines them.
float3 renderLightIrradiance(PrRenderLightRecord light, float3 position, out float3 toLight) {
    uint kind = uint(light.direction.w);
    if (kind == kPrRenderLightDirectional) {
        toLight = -light.direction.xyz;
        return light.color.rgb;
    }
    float3 offset = light.position.xyz - position;
    float distance2 = max(dot(offset, offset), 1e-8);
    float distance = sqrt(distance2);
    toLight = offset / distance;
    float falloff = 1 / distance2;
    if (light.position.w > 0) {
        float ratio = distance / light.position.w;
        float ratio2 = ratio * ratio;
        falloff *= saturate(1 - ratio2 * ratio2);
    }
    if (kind == kPrRenderLightSpot) {
        float cone = saturate(dot(light.direction.xyz, -toLight) * light.cone.x + light.cone.y);
        falloff *= cone * cone;
    }
    return light.color.rgb * falloff;
}

// Returns a sample of one light for a point at `position`, for three numbers from 0 to 1.
RenderLightSample renderLightSample(PrRenderLightRecord light, float3 position, float3 u) {
    RenderLightSample sample = renderLightNoSample();
    uint kind = uint(light.direction.w);
    float3 center = light.position.xyz;
    float3 luminance = light.color.rgb;
    if (kind == kPrRenderLightDirectional) {
        float3 toLight = -normalize(light.direction.xyz);
        float size = light.cone.z;
        if (size > 0)
            toLight = renderSampleCone(toLight, cos(size), u.xy);
        sample.toLight = toLight;
        sample.distance = 3.0e38;
        sample.light = luminance;
        sample.valid = true;
        return sample;
    }
    if (kind == kPrRenderLightPoint || kind == kPrRenderLightSpot) {
        float3 toLight;
        sample.light = renderLightIrradiance(light, position, toLight);
        sample.toLight = toLight;
        sample.distance = length(center - position);
        sample.valid = any(sample.light > 0);
        return sample;
    }
    float pdf = 0;
    if (kind == kPrRenderLightRect || kind == kPrRenderLightDisk) {
        float3 x = light.direction.xyz;
        float3 y = light.cone.xyz;
        float3 across = cross(x, y);
        float area = length(across) * (kind == kPrRenderLightRect ? 4.0 : kRenderPi);
        float2 at = kind == kPrRenderLightRect ? u.xy * 2 - 1 : renderSampleDisc(u.xy);
        float3 offset = center + x * at.x + y * at.y - position;
        float distance = length(offset);
        sample.toLight = offset / max(distance, 1e-12);
        sample.distance = distance;
        pdf = renderLightAreaPdf(area, distance, dot(-sample.toLight, normalize(across)));
    } else if (kind == kPrRenderLightSphere) {
        float radius = light.color.w;
        float3 offset = center - position;
        float distance2 = dot(offset, offset);
        if (distance2 <= radius * radius)
            return sample;
        float distance = sqrt(distance2);
        float cosMax = sqrt(max(0, 1 - radius * radius / distance2));
        float3 toLight = renderSampleCone(offset / distance, cosMax, u.xy);
        // The nearer point where the direction meets the sphere.
        float b = dot(offset, toLight);
        float c = distance2 - radius * radius;
        sample.toLight = toLight;
        sample.distance = b - sqrt(max(b * b - c, 0));
        pdf = renderSampleConePdf(cosMax);
    } else if (kind == kPrRenderLightCylinder) {
        float3 axis = light.direction.xyz;
        float radius = light.color.w;
        float3 across;
        float3 around;
        renderSampleFrame(normalize(axis), across, around);
        float phi = 2 * kRenderPi * u.y;
        float3 normal = across * cos(phi) + around * sin(phi);
        float area = 2 * kRenderPi * radius * 2 * length(axis);
        float3 offset = center + axis * (u.x * 2 - 1) + normal * radius - position;
        float distance = length(offset);
        sample.toLight = offset / max(distance, 1e-12);
        sample.distance = distance;
        pdf = renderLightAreaPdf(area, distance, dot(-sample.toLight, normal));
    }
    if (!(pdf > 0))
        return sample;
    sample.pdf = pdf;
    sample.light = luminance / pdf;
    sample.valid = true;
    return sample;
}

// Returns where a ray from `origin` along the unit `direction` first meets the side of a light of an area that emits
// toward the ray, nearer than `tMax`, or a distance past `tMax`, and writes the density per unit solid angle with which
// renderLightSample chooses that direction.
float renderLightDistance(PrRenderLightRecord light, float3 origin, float3 direction, float tMax, out float pdf) {
    pdf = 0;
    uint kind = uint(light.direction.w);
    float3 center = light.position.xyz;
    if (kind == kPrRenderLightRect || kind == kPrRenderLightDisk) {
        float3 x = light.direction.xyz;
        float3 y = light.cone.xyz;
        float3 across = cross(x, y);
        float3 normal = normalize(across);
        float facing = dot(direction, normal);
        if (facing >= 0)
            return 3.0e38;
        float t = dot(center - origin, normal) / facing;
        if (!(t > 0 && t < tMax))
            return 3.0e38;
        float3 q = origin + direction * t - center;
        float2 at = float2(dot(q, x) / dot(x, x), dot(q, y) / dot(y, y));
        bool inside = kind == kPrRenderLightRect ? all(abs(at) <= 1) : dot(at, at) <= 1;
        if (!inside)
            return 3.0e38;
        float area = length(across) * (kind == kPrRenderLightRect ? 4.0 : kRenderPi);
        pdf = renderLightAreaPdf(area, t, -facing);
        return t;
    }
    if (kind == kPrRenderLightSphere) {
        float radius = light.color.w;
        float3 offset = center - origin;
        float distance2 = dot(offset, offset);
        if (distance2 <= radius * radius)
            return 3.0e38;
        float b = dot(offset, direction);
        float c = distance2 - radius * radius;
        float discriminant = b * b - c;
        if (discriminant < 0)
            return 3.0e38;
        float t = b - sqrt(discriminant);
        if (!(t > 0 && t < tMax))
            return 3.0e38;
        pdf = renderSampleConePdf(sqrt(max(0, 1 - radius * radius / distance2)));
        return t;
    }
    if (kind == kPrRenderLightCylinder) {
        float3 axis = light.direction.xyz;
        float half = length(axis);
        float3 a = axis / half;
        float radius = light.color.w;
        float3 o = origin - center;
        float3 dp = direction - a * dot(direction, a);
        float3 op = o - a * dot(o, a);
        float qa = dot(dp, dp);
        float qb = dot(dp, op);
        float qc = dot(op, op) - radius * radius;
        float discriminant = qb * qb - qa * qc;
        if (qa <= 0 || discriminant < 0)
            return 3.0e38;
        float t = (-qb - sqrt(discriminant)) / qa;
        if (!(t > 0 && t < tMax) || abs(dot(o + direction * t, a)) > half)
            return 3.0e38;
        float3 normal = normalize(op + dp * t);
        float area = 2 * kRenderPi * radius * 2 * half;
        pdf = renderLightAreaPdf(area, t, -dot(direction, normal));
        return t;
    }
    return 3.0e38;
}

// ---------------------------------------------------------------------------------------------------------------------
// Numbers

// The direction numbers of the first four dimensions of Sobol's sequence, by dimension and bit: the first is van der
// Corput's, and the others those of Joe and Kuo's table (new-joe-kuo-6.21201) for the polynomials x + 1, x^2 + x + 1
// and x^3 + x + 1.
static const uint kRenderSobol[4][32] = {
    {
        0x80000000u, 0x40000000u, 0x20000000u, 0x10000000u, 0x08000000u, 0x04000000u, 0x02000000u, 0x01000000u,
        0x00800000u, 0x00400000u, 0x00200000u, 0x00100000u, 0x00080000u, 0x00040000u, 0x00020000u, 0x00010000u,
        0x00008000u, 0x00004000u, 0x00002000u, 0x00001000u, 0x00000800u, 0x00000400u, 0x00000200u, 0x00000100u,
        0x00000080u, 0x00000040u, 0x00000020u, 0x00000010u, 0x00000008u, 0x00000004u, 0x00000002u, 0x00000001u,
    },
    {
        0x80000000u, 0xc0000000u, 0xa0000000u, 0xf0000000u, 0x88000000u, 0xcc000000u, 0xaa000000u, 0xff000000u,
        0x80800000u, 0xc0c00000u, 0xa0a00000u, 0xf0f00000u, 0x88880000u, 0xcccc0000u, 0xaaaa0000u, 0xffff0000u,
        0x80008000u, 0xc000c000u, 0xa000a000u, 0xf000f000u, 0x88008800u, 0xcc00cc00u, 0xaa00aa00u, 0xff00ff00u,
        0x80808080u, 0xc0c0c0c0u, 0xa0a0a0a0u, 0xf0f0f0f0u, 0x88888888u, 0xccccccccu, 0xaaaaaaaau, 0xffffffffu,
    },
    {
        0x80000000u, 0xc0000000u, 0x60000000u, 0x90000000u, 0xe8000000u, 0x5c000000u, 0x8e000000u, 0xc5000000u,
        0x68800000u, 0x9cc00000u, 0xee600000u, 0x55900000u, 0x80680000u, 0xc09c0000u, 0x60ee0000u, 0x90550000u,
        0xe8808000u, 0x5cc0c000u, 0x8e606000u, 0xc5909000u, 0x6868e800u, 0x9c9c5c00u, 0xeeee8e00u, 0x5555c500u,
        0x8000e880u, 0xc0005cc0u, 0x60008e60u, 0x9000c590u, 0xe8006868u, 0x5c009c9cu, 0x8e00eeeeu, 0xc5005555u,
    },
    {
        0x80000000u, 0xc0000000u, 0x20000000u, 0x50000000u, 0xf8000000u, 0x74000000u, 0xa2000000u, 0x93000000u,
        0xd8800000u, 0x25400000u, 0x59e00000u, 0xe6d00000u, 0x78080000u, 0xb40c0000u, 0x82020000u, 0xc3050000u,
        0x208f8000u, 0x51474000u, 0xfbea2000u, 0x75d93000u, 0xa0858800u, 0x914e5400u, 0xdbe79e00u, 0x25db6d00u,
        0x58800080u, 0xe54000c0u, 0x79e00020u, 0xb6d00050u, 0x800800f8u, 0xc00c0074u, 0x200200a2u, 0x50050093u,
    },
};

// Returns the point of dimension `dimension` of Sobol's sequence at `index`, as 32 bits of a fraction.
uint renderSobol(uint index, uint dimension) {
    uint result = 0;
    for (uint bit = 0; index != 0; ++bit) {
        if ((index & 1) != 0)
            result ^= kRenderSobol[dimension][bit];
        index >>= 1;
    }
    return result;
}

// Returns a hash of a word: Wellons's lowbias32, a mix of multiplications and shifts.
uint renderHash(uint x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

// Returns Owen's nested scrambling of the fraction `x` by `seed`: Laine and Karras's hash of its bits reversed, so that
// each bit depends on the bits above it alone (Burley, "Practical Hash-based Owen Scrambling", JCGT 2020, listings 2
// and 3).
uint renderOwen(uint x, uint seed) {
    x = reversebits(x);
    x += seed;
    x ^= x * 0x6c50b47cu;
    x ^= x * 0xb82f1e52u;
    x ^= x * 0xc7afe638u;
    x ^= x * 0x8d22f6e6u;
    return reversebits(x);
}

// Returns four numbers from 0 to 1 of the sample `index` of the sequence of `seed`: the shuffled and scrambled Sobol'
// sequence of Burley's listing 4. Each seed is a sequence of its own, and the first n samples of a sequence are
// stratified in each of its four dimensions and in each pair of the first two.
float4 renderNumbers(uint index, uint seed) {
    uint shuffled = renderOwen(index, seed);
    float4 numbers;
    for (uint d = 0; d < 4; ++d)
        numbers[d] = float(renderOwen(renderSobol(shuffled, d), renderHash(seed + d)) >> 8) / 16777216.0;
    return numbers;
}

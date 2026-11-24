// Lights as the lobes of a shading model see them. A shading model is lit by a light of an area without knowing its
// shape: for each of its lobes, it asks the library for the light as that lobe sees it, and multiplies the answer by
// what it alone knows, such as its Fresnel term and its color.
//
// The library answers for the lobes that a RenderLightRequest names. Each answer is a RenderLightLobe: the integral
// over the light of the light's radiance times the lobe times the cosine, a direction that stands for the light in the
// model's other terms, and the cosine at which to read the lobe's Fresnel term.
//
// - The diffuse lobe, which is 1 (renderLightDiffuse). The integral is the light's irradiance on the surface.
// - The GGX lobe of pr/render_lobes.slang without its Fresnel term, of one width or two (renderLightGgx and
//   renderLightGgxAnisotropic).
//
// A model with several lobes asks for them in one call (renderLightLobes), so that its shaders hold the integral once.
//
// A model reads any other lobe, such as sheen, fuzz or a rough diffuse lobe, at the direction of the diffuse answer,
// and scales it by the diffuse answer's irradiance over that direction's cosine. Such lobes are wide, and change little
// across a light.
//
// For a punctual light, each answer is exact: the lobe at the light's direction, times the light's irradiance and the
// cosine. A light of an area is integrated by linearly transformed cosines: Heitz, Dupuy, Hill and Neubelt, "Real-Time
// Polygonal-Light Shading with Linearly Transformed Cosines" (SIGGRAPH 2016), with the tables that they fitted to the
// GGX lobe (prRenderLtcMatrixTable, pr/render_shaders.h) and the forms of their published shaders
// (webgl/shaders/ltc/ltc_quad.fs and ltc_disk.fs of their code). A parallelogram is clipped by the horizon exactly. An
// ellipse is integrated in closed form by Heitz and Hill's "Real-Time Line- and Disk-Light Shading with Linearly
// Transformed Cosines" (2017), and its horizon is that of a sphere of the same form factor, by their table. The Fresnel
// term is read at the cosine whose Schlick weight is the lobe's mean Schlick weight over the hemisphere, which the
// table gives, so a model's Schlick term integrates as the paper's split of the Fresnel term does.
//
// A point sees a sphere as the disc of its outline, and a cylinder as the rectangle between the two lines of its
// outline (renderLightSurface). The disc spans the sphere's solid angle exactly. The rectangle spans the cylinder's
// exactly for an infinite cylinder, and misses the curve of each end's rim.

#pragma once

#include "pr/render_lobes.slang"
#include "pr/render_records.h"
#include "pr/render_surface.slang"
#include "pr/render_scene.slang"
#include "pr/render_table.slang"

// The library's tables of linearly transformed cosines, which every shader set has after the split sum
// (prRenderLtcMatrixTable and prRenderLtcAmplitudeTable, pr/render_shaders.h).
static const RenderTable kRenderTableLtcMatrix = {float2(0, 32), float2(64, 64)};
static const RenderTable kRenderTableLtcAmplitude = {float2(0, 96), float2(64, 64)};

// ---------------------------------------------------------------------------------------------------------------------
// Form factors

// Returns the part of the vector form factor of a spherical polygon that its edge from the unit direction `a` to the
// unit direction `b` adds: cross(a, b) times the edge's angle over its sine, over 2 pi. The angle over its sine is the
// rational fit of the published shaders' IntegrateEdgeVec, which holds where a and b are nearly equal.
float3 renderLtcEdge(float3 a, float3 b) {
    float x = dot(a, b);
    float y = abs(x);
    float p = 0.8543985 + (0.4965155 + 0.0145206 * y) * y;
    float q = 3.4175940 + (4.1616724 + y) * y;
    float v = p / q;
    float angleOverSine = x > 0 ? v : 0.5 * rsqrt(max(1 - x * x, 1e-7)) - v;
    return cross(a, b) * angleOverSine;
}

// Adds an edge of a polygon, from `a` to `b`, clipped to z >= 0, to the vector form factor `sum`. Where the edge leaves
// the half-space, it writes the point on the plane z = 0 to `exit`, and where it enters, to `entry`. The polygon's part
// above the plane is then closed by the edge from `exit` to `entry`.
void renderLtcClippedEdge(float3 a, float3 b, inout float3 sum, inout float3 exit, inout float3 entry) {
    bool aAbove = a.z > 0;
    bool bAbove = b.z > 0;
    if (aAbove && bAbove) {
        sum += renderLtcEdge(normalize(a), normalize(b));
    } else if (aAbove) {
        exit = normalize(lerp(a, b, a.z / (a.z - b.z)));
        sum += renderLtcEdge(normalize(a), exit);
    } else if (bAbove) {
        entry = normalize(lerp(a, b, a.z / (a.z - b.z)));
        sum += renderLtcEdge(entry, normalize(b));
    }
}

// Returns the vector form factor of the part above z = 0 of the convex quad of the corners `c0` to `c3`, relative to
// the point, in the frame in which the cosine is about z. Its z is the quad's form factor, which is below zero if the
// corners turn clockwise seen from the point. The published shaders clip by a table of the cases. Clipping each edge,
// and closing the polygon along the plane, gives the same polygon without one.
float3 renderLtcQuad(float3 c0, float3 c1, float3 c2, float3 c3) {
    if (c0.z <= 0 && c1.z <= 0 && c2.z <= 0 && c3.z <= 0)
        return float3(0, 0, 0);
    float3 sum = float3(0, 0, 0);
    float3 exit = float3(0, 0, 0);
    float3 entry = float3(0, 0, 0);
    renderLtcClippedEdge(c0, c1, sum, exit, entry);
    renderLtcClippedEdge(c1, c2, sum, exit, entry);
    renderLtcClippedEdge(c2, c3, sum, exit, entry);
    renderLtcClippedEdge(c3, c0, sum, exit, entry);
    if (c0.z <= 0 || c1.z <= 0 || c2.z <= 0 || c3.z <= 0)
        sum += renderLtcEdge(exit, entry);
    return sum;
}

// Returns the roots of the cubic c.x + c.y t + c.z t^2 + c.w t^3, in the order that the ellipse's form factor reads
// them: Blinn's "How to Solve a Cubic Equation" (2007), as the published disk shader's SolveCubic writes it.
float3 renderLtcCubicRoots(float4 c) {
    c.xyz /= c.w;
    c.yz /= 3.0;
    float a = c.w;
    float b = c.z;
    float cc = c.y;
    float d = c.x;
    float3 delta = float3(-c.z * c.z + c.y, -c.y * c.z + c.x, dot(float2(c.z, -c.y), c.xy));
    // A circle has two equal roots, where rounding can take the discriminant below zero.
    float discriminant = max(dot(float2(4.0 * delta.x, -delta.y), delta.zy), 0);

    float2 large;
    {
        float ca = delta.x;
        float da = -2.0 * b * delta.x + delta.y;
        float theta = atan2(sqrt(discriminant), -da) / 3.0;
        float x1 = 2.0 * sqrt(max(-ca, 0)) * cos(theta);
        float x3 = 2.0 * sqrt(max(-ca, 0)) * cos(theta + (2.0 / 3.0) * kRenderPi);
        float xl = (x1 + x3) > 2.0 * b ? x1 : x3;
        large = float2(xl - b, a);
    }
    float2 small;
    {
        float cd = delta.z;
        float dd = -d * delta.y + 2.0 * cc * delta.z;
        float theta = atan2(d * sqrt(discriminant), -dd) / 3.0;
        float x1 = 2.0 * sqrt(max(-cd, 0)) * cos(theta);
        float x3 = 2.0 * sqrt(max(-cd, 0)) * cos(theta + (2.0 / 3.0) * kRenderPi);
        float xs = x1 + x3 < 2.0 * cc ? x1 : x3;
        small = float2(-d, xs + cc);
    }
    float e = large.y * small.y;
    float f = -large.x * small.y - large.y * small.x;
    float g = large.x * small.x;
    float2 middle = float2(cc * f - b * g, -b * f + cc * e);
    float3 root = float3(small.x / small.y, middle.x / middle.y, large.x / large.y);
    if (root.x < root.y && root.x < root.z)
        root = root.yxz;
    else if (root.z < root.x && root.z < root.y)
        root = root.xzy;
    return root;
}

// Returns the form factor of the part above the horizon of a sphere whose form factor is `formFactor` and whose middle
// lies at the cosine `elevation` from the normal, over its whole form factor, from the table of the published code (its
// genSphereTab, which integrates Snyder's form factor of a spherical cap, "Area Light Sources for Real-Time Graphics",
// 1996).
float renderLtcHorizon(uint tables, float elevation, float formFactor) {
    return renderTableSample(tables, kRenderTableLtcAmplitude, float2(elevation * 0.5 + 0.5, formFactor)).z;
}

// An ellipse's form factor and the mean direction of the light that it sends to a cosine lobe about z.
struct RenderLtcEllipse {
    float formFactor;
    float3 direction;
};

// Returns the form factor of the ellipse about `center` of the half-axes `v1` and `v2`, relative to the point, in the
// frame in which the cosine is about z, above the horizon of the sphere of the same form factor (the published disk
// shader's LTC_Evaluate).
RenderLtcEllipse renderLtcEllipse(uint tables, float3 center, float3 v1, float3 v2) {
    // The ellipse's principal axes: the points cos(phi) v1 + sin(phi) v2 farthest from and nearest to its middle, at
    // tan(2 phi) = 2 d12 / (d11 - d22). The published shader solves for the eigenvectors of the quadratic form instead,
    // which rounding in 32 bits makes no number for a nearly round ellipse.
    float d11 = dot(v1, v1);
    float d22 = dot(v2, v2);
    float d12 = dot(v1, v2);
    float phi = 0.5 * atan2(2 * d12, d11 - d22);
    float3 w1 = cos(phi) * v1 + sin(phi) * v2;
    float3 w2 = cos(phi) * v2 - sin(phi) * v1;
    float long2 = dot(w1, w1);
    float short2 = dot(w2, w2);
    RenderLtcEllipse result;
    result.formFactor = 0;
    result.direction = normalize(center);
    // A transform near the horizon can flatten an ellipse to a line, which spans no solid angle, and whose cubic has no
    // roots in 32 bits.
    if (!(short2 > 1e-6 * long2))
        return result;
    float a = 1.0 / long2;
    float b = 1.0 / short2;
    v1 = w1 * sqrt(a);
    v2 = w2 * sqrt(b);
    float3 v3 = cross(v1, v2);
    if (dot(center, v3) < 0.0)
        v3 = -v3;
    float l = dot(v3, center);
    float x0 = dot(v1, center) / l;
    float y0 = dot(v2, center) / l;
    a *= l * l;
    b *= l * l;
    float c0 = a * b;
    float c1 = a * b * (1.0 + x0 * x0 + y0 * y0) - a - b;
    float c2 = 1.0 - a * (1.0 + x0 * x0) - b * (1.0 + y0 * y0);
    float3 roots = renderLtcCubicRoots(float4(c0, c1, c2, 1.0));
    float e1 = roots.x;
    float e2 = roots.y;
    float e3 = roots.z;
    float3 mean = float3(a * x0 / (a - e2), b * y0 / (b - e2), 1.0);
    mean = normalize(mean.x * v1 + mean.y * v2 + mean.z * v3);
    float l1 = sqrt(-e2 / e3);
    float l2 = sqrt(-e2 / e1);
    float formFactor = l1 * l2 * rsqrt((1.0 + l1 * l1) * (1.0 + l2 * l2));
    result.formFactor = formFactor * renderLtcHorizon(tables, mean.z, formFactor);
    result.direction = mean;
    return result;
}

// ---------------------------------------------------------------------------------------------------------------------
// Integrals of a light's surface

// A frame about a surface's normal whose first axis lies in the plane of the normal and the eye.
struct RenderLtcFrame {
    float3 t1;
    float3 t2;
    float3 n;
};

// Returns the frame about the unit normal `n` for the unit direction `toEye`.
RenderLtcFrame renderLtcFrame(float3 n, float3 toEye) {
    RenderLtcFrame frame;
    float3 t1 = toEye - n * dot(toEye, n);
    float length2 = dot(t1, t1);
    if (length2 < 1e-10)
        t1 = cross(n, abs(n.x) < 0.9 ? float3(1, 0, 0) : float3(0, 1, 0));
    frame.t1 = normalize(t1);
    frame.t2 = cross(n, frame.t1);
    frame.n = n;
    return frame;
}

// The inverse of a lobe's linear transform, whose elements outside the plane of the normal and the eye are those of the
// identity, which takes a direction of the frame about the normal to the space in which the lobe is a cosine.
struct RenderLtcTransform {
    float m00;
    float m02;
    float m20;
    float m22;
};

// Returns `v`, a vector of the world, in a frame, and then through a transform.
float3 renderLtcApply(RenderLtcFrame frame, RenderLtcTransform m, float3 v) {
    float3 local = float3(dot(frame.t1, v), dot(frame.t2, v), dot(frame.n, v));
    return float3(m.m00 * local.x + m.m02 * local.z, local.y, m.m20 * local.x + m.m22 * local.z);
}

// Returns the direction of the world that a direction of a transform's space comes from: the transform's inverse, then
// the frame's axes.
float3 renderLtcUnapply(RenderLtcFrame frame, RenderLtcTransform m, float3 v) {
    // The inverse of the transform's 2 by 2 part, times its determinant, which the normalization removes.
    float det = m.m00 * m.m22 - m.m02 * m.m20;
    float3 local = float3(m.m22 * v.x - m.m02 * v.z, det * v.y, -m.m20 * v.x + m.m00 * v.z);
    float3 world = frame.t1 * local.x + frame.t2 * local.y + frame.n * local.z;
    float length2 = dot(world, world);
    return length2 > 1e-20 ? world * rsqrt(length2) : frame.n;
}

// The cosine lobe's own transform: the identity.
static const RenderLtcTransform kRenderLtcIdentity = {1, 0, 0, 1};

// The form factor of a light's surface under a transform, and the mean direction of the light in the world.
struct RenderLtcIntegral {
    float formFactor;
    float3 direction;
};

// Returns the form factor of a light's surface in the space of a transform, in which the lobe is a cosine.
RenderLtcIntegral renderLtcIntegrate(uint tables, RenderLightSurface surface, RenderLtcFrame frame,
    RenderLtcTransform m) {
    RenderLtcIntegral result;
    float3 center = renderLtcApply(frame, m, surface.center);
    float3 x = renderLtcApply(frame, m, surface.axisX);
    float3 y = renderLtcApply(frame, m, surface.axisY);
    if (surface.kind == kRenderLightSurfaceQuad) {
        float3 sum = renderLtcQuad(center - x - y, center + x - y, center + x + y, center - x + y);
        // The surface faces the point, so its form factor has one sign, which the corners' turn decides.
        sum = sum.z < 0 ? -sum : sum;
        result.formFactor = max(sum.z, 0);
        result.direction = renderLtcUnapply(frame, m, sum);
    } else {
        RenderLtcEllipse ellipse = renderLtcEllipse(tables, center, x, y);
        result.formFactor = ellipse.formFactor;
        result.direction = renderLtcUnapply(frame, m, ellipse.direction);
    }
    return result;
}

// ---------------------------------------------------------------------------------------------------------------------
// Lobes

// The kinds of lobe that the library integrates a light over (RenderLightRequest).
static const uint kRenderLightLobeDiffuse = 0;          // the diffuse lobe, which is 1
static const uint kRenderLightLobeGgx = 1;              // a GGX lobe without its Fresnel term
static const uint kRenderLightLobeGgxAnisotropic = 2;   // a GGX lobe of two widths without its Fresnel term

// A lobe of a model's that the library integrates a light over: its kind, the unit normal about which it lies, and the
// terms of a GGX lobe for the eye.
struct RenderLightRequest {
    uint kind;
    float3 normal;
    RenderBrdfLobe ggx;                     // of a lobe of kRenderLightLobeGgx
    RenderBrdfAnisotropicLobe anisotropic;  // of a lobe of kRenderLightLobeGgxAnisotropic
};

// Return a request for the diffuse lobe, a GGX lobe and a GGX lobe of two widths about the unit normal `normal`.
RenderLightRequest renderLightRequestDiffuse(float3 normal) {
    RenderLightRequest request;
    request.kind = kRenderLightLobeDiffuse;
    request.normal = normal;
    request.ggx = renderBrdfLobeOfAlpha(1, 1);
    request.anisotropic = renderBrdfAnisotropicLobe(normal, float3(0, 0, 0), float3(0, 0, 0), 1, 1, normal);
    return request;
}

RenderLightRequest renderLightRequestGgx(float3 normal, RenderBrdfLobe lobe) {
    RenderLightRequest request = renderLightRequestDiffuse(normal);
    request.kind = kRenderLightLobeGgx;
    request.ggx = lobe;
    return request;
}

RenderLightRequest renderLightRequestGgxAnisotropic(float3 normal, RenderBrdfAnisotropicLobe lobe) {
    RenderLightRequest request = renderLightRequestDiffuse(normal);
    request.kind = kRenderLightLobeGgxAnisotropic;
    request.anisotropic = lobe;
    return request;
}

// Returns the inverse transform of the GGX lobe of a roughness, for the eye at the cosine `nv`, and in `amplitude` the
// lobe's magnitude and its Fresnel part (prRenderLtcMatrixTable and prRenderLtcAmplitudeTable).
RenderLtcTransform renderLtcGgx(uint tables, float roughness, float nv, out float2 amplitude) {
    float2 uv = float2(roughness, sqrt(1 - saturate(nv)));
    float4 t = renderTableSample(tables, kRenderTableLtcMatrix, uv);
    amplitude = renderTableSample(tables, kRenderTableLtcAmplitude, uv).xy;
    RenderLtcTransform m;
    m.m00 = t.x;
    m.m20 = t.y;
    m.m02 = t.z;
    m.m22 = t.w;
    return m;
}

// Returns a GGX lobe widened for a punctual light whose source spans `angularRadius` radians, so that a smooth surface
// shows the source as a highlight of its size and not as a point. The source alone is the lobe of width r / 2 for a
// source of radius r: a mirror then shows the middle of the highlight at the radiance of an even disc of that radius,
// since a lobe of width a reflects a light of irradiance E toward the mirrored direction as E / (4 pi a^2). The widths
// add in squares. The lobe keeps its normalization, so the light's energy does not change, and a rough lobe barely
// changes. A mirror shows a spot whose radiance falls to half at 0.64 r from its middle and has GGX's long tail, in
// place of a disc with a sharp edge.
RenderBrdfLobe renderLightWidened(RenderBrdfLobe lobe, float angularRadius) {
    float spread = 0.5 * angularRadius;
    RenderBrdfLobe widened = lobe;
    widened.alpha2 = min(lobe.alpha2 + spread * spread, 1);
    return widened;
}

// Returns a light as one lobe of a model sees it, for the eye along `toEye` (RenderLightLobe).
//
// For a light of an area, the GGX lobe of two widths is gathered by the isotropic lobe of the widths' geometric mean,
// which keeps the area of the lobe's footprint, since the tables are of isotropic lobes. A GGX lobe's Fresnel term is
// read at the cosine whose Schlick weight (1 - c)^5 is the lobe's mean weight: its Fresnel part over its magnitude.
RenderLightLobe renderLightLobe(uint tables, RenderShadingLight light, float3 toEye, RenderLightRequest request) {
    float3 n = request.normal;
    RenderLightLobe lobe;
    if (light.surface.kind == kRenderLightSurfaceNone) {
        lobe.toLight = light.toLight;
        lobe.halfCosine = renderLightHalfCosine(toEye, light.toLight);
        float nl = dot(n, light.toLight);
        float value = saturate(nl);
        if (request.kind != kRenderLightLobeDiffuse) {
            value = 0;
            if (nl > 0) {
                float3 h = normalize(toEye + light.toLight);
                if (request.kind == kRenderLightLobeGgx)
                    value = renderBrdfGgx(renderLightWidened(request.ggx, light.angularRadius), saturate(dot(n, h)), nl) * nl;
                else
                    value = renderBrdfGgxAnisotropic(request.anisotropic, n, h, light.toLight) * nl;
            }
        }
        lobe.radiance = light.irradiance * value;
        return lobe;
    }
    RenderLtcFrame frame = renderLtcFrame(n, toEye);
    RenderLtcTransform m = kRenderLtcIdentity;
    float2 amplitude = float2(kRenderPi, 0);
    if (request.kind != kRenderLightLobeDiffuse) {
        float alpha = sqrt(request.ggx.alpha2);
        float nv = request.ggx.nv;
        if (request.kind == kRenderLightLobeGgxAnisotropic) {
            alpha = sqrt(request.anisotropic.alphaT * request.anisotropic.alphaB);
            nv = request.anisotropic.nv;
        }
        m = renderLtcGgx(tables, sqrt(alpha), nv, amplitude);
    }
    RenderLtcIntegral integral = renderLtcIntegrate(tables, light.surface, frame, m);
    lobe.radiance = light.surface.luminance * (amplitude.x * integral.formFactor);
    lobe.toLight = integral.direction;
    lobe.halfCosine = renderLightHalfCosine(toEye, integral.direction);
    if (request.kind != kRenderLightLobeDiffuse)
        lobe.halfCosine = 1 - pow(saturate(amplitude.y / max(amplitude.x, 1e-6)), 0.2);
    return lobe;
}

// The most lobes that a model asks for at once (renderLightLobes).
static const uint kRenderLightMaxLobes = 5;

// A model's lobes, which renderLightLobes asks for one at a time by their indices, from 0 below kRenderLightMaxLobes.
// The model makes each request from its surface and its context when it is asked, so that the requests are not all held
// at once beside the integral.
interface IRenderLightRequests {
    RenderLightRequest request(uint lobe);
}

// Writes a light as each lobe of `requests` whose bit `asked` has sees it to `lobes`, for the eye along `toEye`, and a
// lobe that gathers nothing for each of the others. A model with several lobes asks for them together, so that its
// shaders hold the integral of a light's surface once: a device's compiler may inline every function, and the integral
// is the largest code that shading has.
//
// The loop over the lobes is not unrolled, and it writes the array at constant indices alone. On Metal, the OpenPBR
// model's arrays indexed by a variable drew numbers that changed from one run to the next.
void renderLightLobes<R : IRenderLightRequests>(uint tables, RenderShadingLight light, float3 toEye, R requests,
    uint asked, out RenderLightLobe lobes[kRenderLightMaxLobes]) {
    [unroll]
    for (uint k = 0; k < kRenderLightMaxLobes; ++k) {
        lobes[k].radiance = float3(0, 0, 0);
        lobes[k].toLight = light.toLight;
        lobes[k].halfCosine = 0;
    }
    [loop]
    for (uint i = 0; i < kRenderLightMaxLobes; ++i) {
        if ((asked & (1u << i)) == 0)
            continue;
        RenderLightLobe lobe = renderLightLobe(tables, light, toEye, requests.request(i));
        [unroll]
        for (uint k = 0; k < kRenderLightMaxLobes; ++k) {
            if (i == k)
                lobes[k] = lobe;
        }
    }
}

void renderLightLobes<R : IRenderLightRequests>(RenderShadingLight light, float3 toEye, R requests, uint asked,
    out RenderLightLobe lobes[kRenderLightMaxLobes]) {
    renderLightLobes(renderFrameTables(), light, toEye, requests, asked, lobes);
}

// Return a light as the diffuse lobe, a GGX lobe or a GGX lobe of two widths about the unit normal `normal` sees it, as
// renderLightLobe does: for a model that asks for one lobe.
RenderLightLobe renderLightDiffuse(RenderShadingLight light, float3 normal, float3 toEye) {
    return renderLightLobe(renderFrameTables(), light, toEye, renderLightRequestDiffuse(normal));
}

RenderLightLobe renderLightGgx(RenderShadingLight light, float3 normal, float3 toEye, RenderBrdfLobe lobe) {
    return renderLightLobe(renderFrameTables(), light, toEye, renderLightRequestGgx(normal, lobe));
}

RenderLightLobe renderLightGgxAnisotropic(RenderShadingLight light, float3 normal, float3 toEye,
    RenderBrdfAnisotropicLobe lobe) {
    return renderLightLobe(renderFrameTables(), light, toEye, renderLightRequestGgxAnisotropic(normal, lobe));
}

// ---------------------------------------------------------------------------------------------------------------------
// A light's surface at a point

// Returns the surface of a light of an area that a point sees, relative to the point, with the light's luminance dimmed
// by its range as a point light's is, or no surface for a punctual light or a point that the light does not face.
RenderLightSurface renderLightSurface(PrRenderLightRecord light, float3 position) {
    RenderLightSurface surface;
    surface.kind = kRenderLightSurfaceNone;
    surface.center = light.position.xyz - position;
    surface.axisX = float3(0, 0, 0);
    surface.axisY = float3(0, 0, 0);
    surface.luminance = light.color.rgb;
    uint kind = uint(light.direction.w);
    float3 center = surface.center;
    if (kind == kPrRenderLightRect || kind == kPrRenderLightDisk) {
        float3 x = light.direction.xyz;
        float3 y = light.cone.xyz;
        if (dot(cross(x, y), center) >= 0)
            return surface;
        surface.kind = kind == kPrRenderLightRect ? kRenderLightSurfaceQuad : kRenderLightSurfaceEllipse;
        surface.axisX = x;
        surface.axisY = y;
    } else if (kind == kPrRenderLightSphere) {
        // The disc of the sphere's outline: it lies where the cone that touches the sphere does, and spans its solid
        // angle.
        float radius = light.color.w;
        float length2 = dot(center, center);
        if (radius <= 0 || length2 <= 0)
            return surface;
        float length = sqrt(length2);
        float3 toward = center / length;
        float ratio = radius / max(length, radius * 1.001);
        float outline = radius * sqrt(1 - ratio * ratio);
        float3 x = cross(toward, abs(toward.x) < 0.9 ? float3(1, 0, 0) : float3(0, 1, 0));
        x = normalize(x);
        surface.kind = kRenderLightSurfaceEllipse;
        surface.center = toward * (length * (1 - ratio * ratio));
        surface.axisX = x * outline;
        surface.axisY = cross(x, toward) * outline;
    } else if (kind == kPrRenderLightCylinder) {
        // The rectangle between the two lines of the cylinder's outline, at its length.
        float3 axis = light.direction.xyz;
        float radius = light.color.w;
        float half = length(axis);
        if (radius <= 0 || half <= 0)
            return surface;
        float3 along = axis / half;
        float3 away = -center - along * dot(-center, along);
        float length = length(away);
        float3 outward = length > 0 ? away / length : normalize(cross(along, abs(along.x) < 0.9 ? float3(1, 0, 0)
                                                                                              : float3(0, 1, 0)));
        float ratio = radius / max(length, radius * 1.001);
        float3 across = cross(along, outward) * (radius * sqrt(1 - ratio * ratio));
        surface.kind = kRenderLightSurfaceQuad;
        surface.center = center + outward * (radius * ratio);
        surface.axisX = axis;
        surface.axisY = dot(cross(axis, across), surface.center) < 0 ? across : -across;
    } else {
        return surface;
    }
    if (light.position.w > 0) {
        float ratio2 = dot(center, center) / (light.position.w * light.position.w);
        surface.luminance *= saturate(1 - ratio2 * ratio2);
    }
    return surface;
}

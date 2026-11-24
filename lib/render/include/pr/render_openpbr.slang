// OpenPBR Surface as a shading model of lib/render: a surface of its own that lights itself, as IRenderSurface asks. It
// is the library's second physically based model, beside the Khronos PBR model (pr/render_brdf.slang), and a shader set
// has it only if it lists the material type of pr/render_material_openpbr.slang, as it lists any type. The model
// prepares a context for each pixel, with what its layers reflect toward the eye, which every light and the environment
// share.
//
// The model follows the OpenPBR Surface specification v1.1 (Academy Software Foundation), whose sections the comments
// name, and its MaterialX reference implementation (libraries/bxdf/open_pbr_surface.mtlx and the GLSL of
// libraries/pbrlib), where the specification leaves a choice to the implementation. Its structure is the
// specification's ("Formalism", "Model"):
//
//     surface = layer(coated base, fuzz, fuzz_weight)
//     coated base = layer(base substrate, coat, coat_weight)
//     base substrate = mix(dielectric base, metal, base_metalness)
//     dielectric base = layer(mix(opaque base, translucent base, transmission_weight), specular)
//     opaque base = mix(diffuse, subsurface, subsurface_weight)
//
// Each layer is combined by albedo scaling ("Formalism", "Layering"): the layer's lobe, over what is under it times one
// minus the layer's directional albedo toward the eye. So a layer that reflects all it does not pass on, over a base
// that returns all it receives, returns all it receives (the white furnace). The lobes are the library's
// (pr/render_lobes.slang), which the Khronos model mixes by Fresnel terms instead.
//
// The model reads every input of the specification. What a rasterizer cannot compute, it degrades, as the specification
// asks of an implementation ("Introduction": a renderer that lacks a feature ignores it or approximates it):
//
// - The translucent base shows the scene behind the surface, bent by the surface's index of refraction and blurred by
//   its roughness, each channel by an index of its own with dispersion. The model has no input for the length of the
//   path through the object, which a path tracer finds, so the material gives one: the surface's `thickness`. The
//   medium absorbs along that length by Beer's law, from transmission_color and transmission_depth. The medium's
//   scattering (transmission_scatter and its anisotropy) is not drawn. A light behind the surface shows as the scene
//   behind shows it, and has no highlight of its own on the surface.
// - Subsurface scattering is drawn as a diffuse lobe of subsurface_color: the color that the specification defines as
//   the multiple-scattering albedo. Light does not bleed along the surface, so subsurface_radius, its scale and its
//   anisotropy change nothing. In thin-walled mode the lobe is half reflected and half transmitted through the wall, as
//   the specification gives it ("Thin-walled mode").
// - In thin-walled mode the translucent base does not bend light, and transmission_color tints what passes.
// - A light of an area lights each lobe by the library's integral of the lobe over its shape
//   (pr/render_light_shapes.slang). The fuzz and the rough diffuse lobe are read at the direction from which the
//   diffuse lobe receives the light.
// - Anisotropy stretches each lobe under a punctual light exactly. A light of an area lights the isotropic lobe of the
//   widths' geometric mean. Under the environment, the lobe gathers the cube that was
//   filtered for an isotropic lobe, about a mirror direction that is bent as the Khronos model bends it, and each
//   lobe's albedo is that of the isotropic lobe of the same mean roughness.
// - The fuzz is shaded once, about the coat's normal by the coat's weight, where the specification asks for the fuzz
//   to follow each of the two normals ("Fuzz").
//
// The GGX lobe and the split sum of the environment's reflection are the library's (pr/render_lobes.slang and
// pr/render_shading.slang), so the two models share their microfacets and their environment.

#pragma once

#include "pr/render_brdf.slang"
#include "pr/render_environment.slang"
#include "pr/render_shading.slang"

// What OpenPBR reads at a point of a surface: the parameters of the specification that the model implements, as the
// material computed them there.
struct RenderOpenPbrSurface {
    float3 baseColor;           // base_color times base_weight, linear
    float alpha;                // geometry_opacity
    float3 specularColor;       // specular_color
    float specularWeight;       // specular_weight
    float3 coatColor;           // coat_color
    float coatWeight;           // coat_weight
    float3 fuzzColor;           // fuzz_color
    float fuzzWeight;           // fuzz_weight
    float3 emission;            // emission_color times emission_luminance
    float metalness;            // base_metalness
    float3 normal;              // geometry_normal and geometry_coat_normal, in the world, of unit length
    float specularRoughness;    // specular_roughness
    float specularIor;          // specular_ior
    float coatRoughness;        // coat_roughness
    float coatIor;              // coat_ior
    float coatDarkening;        // coat_darkening
    float fuzzRoughness;        // fuzz_roughness
    float thinFilmWeight;       // thin_film_weight
    float thinFilmThickness;    // thin_film_thickness, in micrometers
    float thinFilmIor;          // thin_film_ior
    float occlusion;            // the part of the environment's light that reaches the point, from 0 to 1

    float diffuseRoughness;     // base_diffuse_roughness
    float specularAnisotropy;   // specular_roughness_anisotropy
    float3 tangent;             // geometry_tangent, in the world, of any length
    float3 coatNormal;          // geometry_coat_normal, in the world, of unit length
    float coatAnisotropy;       // coat_roughness_anisotropy
    float3 coatTangent;         // geometry_coat_tangent, in the world, of any length

    float transmissionWeight;   // transmission_weight
    float3 transmissionColor;   // transmission_color
    float transmissionDepth;    // transmission_depth, in the world's units
    // transmission_dispersion_scale over transmission_dispersion_abbe_number, or zero for no dispersion.
    float dispersion;

    float subsurfaceWeight;     // subsurface_weight
    float3 subsurfaceColor;     // subsurface_color
    bool thinWalled;            // geometry_thin_walled

    // What a rasterizer needs in place of the object's interior: the point of the surface in the world, and the length
    // of the path of a transmitted ray through the object under it, in the world.
    float3 position;
    float thickness;
};

// Returns OpenPBR's defaults with the normal `normal` (the specification's parameter tables).
RenderOpenPbrSurface renderOpenPbrSurfaceDefault(float3 normal) {
    RenderOpenPbrSurface surface;
    surface.baseColor = float3(0.8, 0.8, 0.8);
    surface.alpha = 1;
    surface.specularColor = float3(1, 1, 1);
    surface.specularWeight = 1;
    surface.coatColor = float3(1, 1, 1);
    surface.coatWeight = 0;
    surface.fuzzColor = float3(1, 1, 1);
    surface.fuzzWeight = 0;
    surface.emission = float3(0, 0, 0);
    surface.metalness = 0;
    surface.normal = normal;
    surface.specularRoughness = 0.3;
    surface.specularIor = 1.5;
    surface.coatRoughness = 0;
    surface.coatIor = 1.6;
    surface.coatDarkening = 1;
    surface.fuzzRoughness = 0.5;
    surface.thinFilmWeight = 0;
    surface.thinFilmThickness = 0.5;
    surface.thinFilmIor = 1.4;
    surface.occlusion = 1;
    surface.diffuseRoughness = 0;
    surface.specularAnisotropy = 0;
    surface.tangent = float3(0, 0, 0);
    surface.coatNormal = normal;
    surface.coatAnisotropy = 0;
    surface.coatTangent = float3(0, 0, 0);
    surface.transmissionWeight = 0;
    surface.transmissionColor = float3(1, 1, 1);
    surface.transmissionDepth = 0;
    surface.dispersion = 0;
    surface.subsurfaceWeight = 0;
    surface.subsurfaceColor = float3(0.8, 0.8, 0.8);
    surface.thinWalled = false;
    surface.position = float3(0, 0, 0);
    surface.thickness = 0;
    return surface;
}

// ---------------------------------------------------------------------------------------------------------------------
// Lobes

// What a GGX lobe returns of an even environment seen at a cosine: its directional albedo after one bounce and after
// every bounce, and the factor between them, which the lobe's direct light is scaled by.
struct RenderOpenPbrAlbedo {
    float3 single;
    float3 total;
    float3 compensation;
};

// Returns the albedo of a GGX lobe of `roughness`, whose Fresnel term reflects `f0` at normal incidence and `mirrored`
// toward the eye's mirror direction, seen at the cosine `nv`.
//
// The library's split sum is the albedo of a lobe with Schlick's term. The lobe's own term differs from Schlick's (the
// Fresnel equations for a dielectric, F82 for a metal, and a thin film's interference), so the albedo is scaled by the
// ratio of the two terms in the mirror direction. At a roughness of 0 the result is the lobe's own term, to the table's
// accuracy, and a lobe whose term is zero, such as a dielectric of specular weight 0, reflects nothing.
//
// The light that bounces between microfacets more than once is added back as the library's Pbr model adds it
// (Fdez-Aguera, "A Multiple-Scattering Microfacet Model for Real-Time Image-based Lighting", JCGT 2019), which the
// specification leaves to the implementation ("Microfacet model", which names Kulla and Conty 2017 and Turquin 2019).
// The compensation is the same factor for direct light, as MaterialX's mx_ggx_energy_compensation scales it, so a white
// metal conserves energy under a light as it does under the environment.
RenderOpenPbrAlbedo renderOpenPbrLobeAlbedo(float3 f0, float3 mirrored, float roughness, float nv) {
    float2 split = renderSplitSum(roughness, nv);
    float3 schlick = renderFresnelSchlick(f0, nv);
    float lost = 1 - (split.x + split.y);
    float3 average = f0 + (1 - f0) / 21;
    RenderOpenPbrAlbedo result;
    result.single = (f0 * split.x + split.y) * (mirrored / max(schlick, 1e-6));
    result.compensation = 1 / (1 - average * lost);
    result.total = result.single * result.compensation;
    return result;
}

// Returns the roughness of the base under the coat: the coat widens what the base reflects ("Coat", "Roughening").
float renderOpenPbrBaseRoughness(RenderOpenPbrSurface surface) {
    float r = surface.specularRoughness;
    float coat = surface.coatRoughness;
    float coated = pow(min(1.0, r * r * r * r + 2 * coat * coat * coat * coat), 0.25);
    return lerp(r, coated, surface.coatWeight);
}

// Returns the relative index of refraction of the specular layer: of the base against the outside, or under the coat
// against the coat, mixed by the coat's weight ("Coat", equation of the specular IOR ratio). A ratio below 1 under the
// coat is inverted, as the specification's "Total internal reflection" suggests and MaterialX does. The specular weight
// then scales the layer's reflection at normal incidence by changing the ratio ("Dielectric base").
float renderOpenPbrSpecularEta(RenderOpenPbrSurface surface) {
    float underCoat = surface.specularIor / surface.coatIor;
    if (underCoat < 1)
        underCoat = 1 / underCoat;
    float eta = lerp(surface.specularIor, underCoat, surface.coatWeight);
    float f0 = renderIorToF0(eta);
    float epsilon = sign(eta - 1) * sqrt(clamp(surface.specularWeight * f0, 0, 0.99999));
    return (1 + epsilon) / (1 - epsilon);
}

// The Fresnel terms of the base's two lobes at one cosine, with the thin film mixed in by its weight.
struct RenderOpenPbrBaseFresnel {
    float3 dielectric;
    float3 metal;
};

// Returns the Fresnel terms of the base at the cosine `cosine`. The metal's includes the specular weight, which scales
// the metal's whole lobe ("Metal").
RenderOpenPbrBaseFresnel renderOpenPbrBaseFresnel(RenderOpenPbrSurface surface, float eta, float cosine) {
    RenderOpenPbrBaseFresnel fresnel;
    fresnel.dielectric = renderFresnelDielectric(cosine, eta);
    fresnel.metal = renderFresnelF82(surface.baseColor, surface.specularColor, cosine);
    if (surface.thinFilmWeight > 0) {
        float w = surface.thinFilmWeight;
        float t = surface.thinFilmThickness;
        float n = surface.thinFilmIor;
        float3 none = float3(0, 0, 0);
        fresnel.dielectric =
            lerp(fresnel.dielectric, renderThinFilmAiry(cosine, n, t, eta, false, none, none), w);
        fresnel.metal = lerp(fresnel.metal,
            renderThinFilmAiry(cosine, n, t, eta, true, surface.baseColor, surface.specularColor), w);
    }
    fresnel.metal *= surface.specularWeight;
    return fresnel;
}

// Returns what the base's two lobes reflect at normal incidence, as renderOpenPbrBaseFresnel returns their terms at a
// cosine. A pixel needs it once, for the albedo of each lobe.
RenderOpenPbrBaseFresnel renderOpenPbrBaseF0(RenderOpenPbrSurface surface, float eta) {
    float f0 = renderIorToF0(eta);
    RenderOpenPbrBaseFresnel fresnel;
    fresnel.dielectric = float3(f0, f0, f0);
    fresnel.metal = surface.baseColor;
    if (surface.thinFilmWeight > 0) {
        float w = surface.thinFilmWeight;
        float t = surface.thinFilmThickness;
        float n = surface.thinFilmIor;
        float3 none = float3(0, 0, 0);
        fresnel.dielectric = lerp(fresnel.dielectric, renderThinFilmAiry(1, n, t, eta, false, none, none), w);
        fresnel.metal = lerp(fresnel.metal,
            renderThinFilmAiry(1, n, t, eta, true, surface.baseColor, surface.specularColor), w);
    }
    fresnel.metal *= surface.specularWeight;
    return fresnel;
}

// What the coat does to the light of the base, for the eye alone: the length of the eye's path through the coat, and
// the darkening of the base by the light that the coat reflects back onto it.
struct RenderOpenPbrCoatedBase {
    float eyePath;      // half of one over the cosine of the eye's direction inside the coat
    float3 darkened;
};

// Returns the eye's part of the coat's effect on the base, for the eye at the cosine `nv` ("Coat").
//
// The coat absorbs along the paths that light takes through it, which are longer at a slant: coat_color is the square
// of its transmittance at normal incidence, and a path at the cosine c inside the coat passes through 1 / c of it
// ("View-dependent absorption"). Light that the coat reflects back onto the base, more than once, darkens and saturates
// it, by the internal reflection of a coat over a rough base and the base's albedo as MaterialX estimates them
// ("Darkening").
RenderOpenPbrCoatedBase renderOpenPbrCoatedBasePrepare(RenderOpenPbrSurface surface, float nv) {
    float eta = surface.coatIor;
    float inV = sqrt(max(1 - (1 - nv * nv) / (eta * eta), 1e-4));
    float internal = 1 - (1 - renderIorToF0(eta)) / (eta * eta);
    float3 baseAlbedo = lerp(surface.baseColor, surface.baseColor * surface.specularWeight, surface.metalness);
    float3 darkening = (1 - internal) / (1 - baseAlbedo * internal);
    RenderOpenPbrCoatedBase coated;
    coated.eyePath = 0.5 / inV;
    coated.darkened = lerp(float3(1, 1, 1), darkening, surface.coatWeight * surface.coatDarkening);
    return coated;
}

// Returns the factor by which the coat dims the light of the base, which passes through the coat toward the light at
// the cosine `nl` and toward the eye, where the coat's albedo toward the eye is `coatAlbedo` ("Coat", "Formalism": the
// coated base is coat_weight times the coat's lobe over this times the base).
float3 renderOpenPbrCoatedBase(RenderOpenPbrSurface surface, RenderOpenPbrCoatedBase coated, float nl, float coatAlbedo) {
    float eta = surface.coatIor;
    float inL = sqrt(max(1 - (1 - nl * nl) / (eta * eta), 1e-4));
    float3 transmitted = pow(max(surface.coatColor, 1e-6), 0.5 / inL + coated.eyePath);
    return lerp(float3(1, 1, 1), transmitted * (1 - coatAlbedo), surface.coatWeight) * coated.darkened;
}

// Returns the directional albedo of the fuzz toward the eye at the cosine `nv`, times its weight: the part of the light
// that the fuzz scatters and does not pass on to what is under it ("Fuzz").
float renderOpenPbrFuzzAlbedo(RenderOpenPbrSurface surface, float nv) {
    if (surface.fuzzWeight <= 0)
        return 0;
    return renderFuzzAlbedo(surface.fuzzRoughness, nv) * surface.fuzzWeight;
}

// Returns the GGX lobe of two widths of a roughness and an anisotropy, about `normal`, stretched along `tangent`
// ("Microfacet model": alpha_t = r^2 sqrt(2 / (1 + (1 - a)^2)) and alpha_b = (1 - a) alpha_t, which keep the mean of
// the squared widths whatever the anisotropy). A tangent of zero gives any direction, which a lobe without anisotropy
// does not show.
RenderBrdfAnisotropicLobe renderOpenPbrAnisotropicLobe(float3 normal, float3 tangent, float roughness, float anisotropy,
    float3 toEye) {
    float3 t = tangent - normal * dot(normal, tangent);
    float length2 = dot(t, t);
    if (length2 < 1e-12) {
        t = cross(normal, abs(normal.x) < 0.9 ? float3(1, 0, 0) : float3(0, 1, 0));
        length2 = dot(t, t);
    }
    t *= rsqrt(length2);
    float keeps = 1 - saturate(anisotropy);
    float alphaT = renderBrdfAlpha(roughness) * sqrt(2 / (1 + keeps * keeps));
    return renderBrdfAnisotropicLobe(normal, t, cross(normal, t), min(alphaT, 1), max(keeps * alphaT, 0.001), toEye);
}

// Returns what the medium of a surface that transmits keeps of the light that crosses the surface's thickness
// ("Translucent base": Beer's law, where white light has the color transmission_color after transmission_depth). With a
// depth of zero the medium is absent and the color tints the light, as it does through a thin wall ("Thin-walled mode":
// the color is the wall's transmittance).
float3 renderOpenPbrTransmittance(RenderOpenPbrSurface surface) {
    if (surface.thinWalled || surface.transmissionDepth <= 0)
        return surface.transmissionColor;
    return pow(max(surface.transmissionColor, 1e-6), surface.thickness / surface.transmissionDepth);
}

// Returns the light from behind a surface along the eye's ray, refracted by an index of refraction of `ior`. A thin
// wall does not refract the ray (renderOpenPbrTransmitted).
float3 renderOpenPbrBehind<A : IRenderSurroundings>(RenderOpenPbrSurface surface, float3 toEye, float ior, float blur,
    A surroundings) {
    float3 direction = -toEye;
    float thickness = 0;
    if (!surface.thinWalled) {
        thickness = surface.thickness;
        direction = refract(-toEye, surface.normal, 1 / ior);
        if (dot(direction, direction) <= 0)
            direction = -toEye;
    }
    return surroundings.behind(surface.position + direction * thickness, direction, blur);
}

// Returns the light that a surface transmits toward the eye from behind it, before the medium's absorption: the scene
// behind the surface where the eye's ray leaves it, after the surface's thickness along the direction that its index of
// refraction bends the ray into, or the environment along that direction in a pass without that scene. A thin wall does
// not bend the ray. Dispersion bends each channel by an index of its own: the indices spread about the surface's by
// (ior - 1) / (2 abbe), which is the spread of the Abbe number's definition between the F and C lines, as
// KHR_materials_dispersion applies it too.
float3 renderOpenPbrTransmitted<A : IRenderSurroundings>(RenderOpenPbrSurface surface, float3 toEye, float roughness,
    A surroundings) {
    float ior = max(surface.specularIor, 1e-3);
    float blur = surface.thinWalled ? roughness : renderBrdfTransmissionRoughness(roughness, ior);
    float spread = surface.thinWalled ? 0 : (ior - 1) * 0.5 * surface.dispersion;
    if (spread <= 0)
        return renderOpenPbrBehind(surface, toEye, ior, blur, surroundings);
    return float3(renderOpenPbrBehind(surface, toEye, ior - spread, blur, surroundings).r,
        renderOpenPbrBehind(surface, toEye, ior, blur, surroundings).g,
        renderOpenPbrBehind(surface, toEye, ior + spread, blur, surroundings).b);
}

// ---------------------------------------------------------------------------------------------------------------------
// The shading model

// What OpenPBR computes of a surface and the eye alone, once for a pixel: the roughness and the index of the base under
// the coat, each GGX lobe's terms for the eye, and what each layer reflects toward the eye, which decides what it
// passes to the layer under it. Every light of the pixel, the environment and the emission read it.
struct RenderOpenPbrContext {
    float nv;                   // the cosine of the normal with the eye
    float roughness;            // of the base, under the coat
    float eta;                  // the relative index of refraction of the specular layer
    RenderBrdfLobe baseLobe;
    RenderBrdfLobe coatLobe;
    RenderOpenPbrAlbedo dielectric;   // the albedo of the base's dielectric lobe
    RenderOpenPbrAlbedo metal;        // the albedo of the base's metal lobe
    RenderOpenPbrAlbedo coat;         // the coat's albedo, in x
    float coatFresnel;                // what the coat's interface reflects at the eye's angle
    RenderOpenPbrCoatedBase coated;
    float fuzz;                                // the fuzz's albedo times its weight
    float coatNv;                              // the cosine of the coat's normal with the eye
    float3 fuzzNormal;                         // the normal that the fuzz follows
    RenderBrdfAnisotropicLobe baseAnisotropic; // the base's lobe with two widths, for a surface with anisotropy
    RenderBrdfAnisotropicLobe coatAnisotropic;
    float3 opaque;              // the albedo of the opaque base: the diffuse color and the subsurface color, mixed
};

// Returns the context of a surface for the unit direction `toEye`.
RenderOpenPbrContext renderOpenPbrPrepare(RenderOpenPbrSurface surface, float3 toEye) {
    RenderOpenPbrContext context;
    float nv = max(dot(surface.normal, toEye), 1e-4);
    context.nv = nv;
    context.roughness = renderOpenPbrBaseRoughness(surface);
    context.eta = renderOpenPbrSpecularEta(surface);
    context.baseLobe = renderBrdfLobe(context.roughness, nv);
    float coatNv = max(dot(surface.coatNormal, toEye), 1e-4);
    context.coatNv = coatNv;
    context.coatLobe = renderBrdfLobe(surface.coatRoughness, coatNv);
    context.baseAnisotropic =
        renderOpenPbrAnisotropicLobe(surface.normal, surface.tangent, context.roughness, surface.specularAnisotropy, toEye);
    context.coatAnisotropic = renderOpenPbrAnisotropicLobe(surface.coatNormal, surface.coatTangent,
        surface.coatRoughness, surface.coatAnisotropy, toEye);
    context.fuzzNormal = normalize(lerp(surface.normal, surface.coatNormal, surface.coatWeight));
    context.opaque = lerp(surface.baseColor, surface.subsurfaceColor, surface.subsurfaceWeight);
    RenderOpenPbrBaseFresnel atEye = renderOpenPbrBaseFresnel(surface, context.eta, nv);
    RenderOpenPbrBaseFresnel atNormal = renderOpenPbrBaseF0(surface, context.eta);
    context.dielectric = renderOpenPbrLobeAlbedo(atNormal.dielectric, atEye.dielectric, context.roughness, nv);
    context.metal = renderOpenPbrLobeAlbedo(atNormal.metal, atEye.metal, context.roughness, nv);
    float coatF0 = renderIorToF0(surface.coatIor);
    float coatMirrored = renderFresnelDielectric(coatNv, surface.coatIor);
    context.coat = renderOpenPbrLobeAlbedo(float3(coatF0, coatF0, coatF0),
        float3(coatMirrored, coatMirrored, coatMirrored), surface.coatRoughness, coatNv);
    context.coatFresnel = coatMirrored;
    context.coated = renderOpenPbrCoatedBasePrepare(surface, coatNv);
    context.fuzz = renderOpenPbrFuzzAlbedo(surface, max(dot(context.fuzzNormal, toEye), 1e-4));
    return context;
}

// A light as the lobes of OpenPBR see it: each lobe's integral of the light, which the model multiplies by its Fresnel
// terms, its colors and its layering (RenderLightLobe, pr/render_lobes.slang). A lobe that the surface lacks may be
// zero. renderOpenPbrLight gathers it for any light of the scene, and renderOpenPbrLightFrom for light from one
// direction.
struct RenderOpenPbrLight {
    RenderLightLobe diffuse;    // the diffuse lobe about the normal
    RenderLightLobe behind;     // the diffuse lobe about the reversed normal: the light that a thin wall passes
    RenderLightLobe specular;   // the base's GGX lobe, without Fresnel
    RenderLightLobe coat;       // the coat's GGX lobe about the coat's normal, without Fresnel
    RenderLightLobe fuzz;       // the diffuse lobe about the normal that the fuzz follows
};

// Returns light that arrives from the unit direction `toLight` with unit irradiance on a plane that faces it, as the
// lobes of a surface see it, for the eye along `toEye`.
RenderOpenPbrLight renderOpenPbrLightFrom(RenderOpenPbrSurface surface, RenderOpenPbrContext context, float3 toEye,
    float3 toLight) {
    float3 n = surface.normal;
    float3 cn = surface.coatNormal;
    float3 h = normalize(toEye + toLight);
    float3 unit = float3(1, 1, 1);
    float nl = dot(n, toLight);
    float cnl = saturate(dot(cn, toLight));
    float ggx = 0;
    if (nl > 0) {
        ggx = surface.specularAnisotropy > 0 ? renderBrdfGgxAnisotropic(context.baseAnisotropic, n, h, toLight)
                                             : renderBrdfGgx(context.baseLobe, saturate(dot(n, h)), nl);
    }
    float coat = 0;
    if (cnl > 0) {
        coat = surface.coatAnisotropy > 0 ? renderBrdfGgxAnisotropic(context.coatAnisotropic, cn, h, toLight)
                                          : renderBrdfGgx(context.coatLobe, saturate(dot(cn, h)), cnl);
    }
    RenderOpenPbrLight light;
    light.diffuse = renderLightLobeAt(toEye, toLight, unit, saturate(nl));
    light.behind = renderLightLobeAt(toEye, toLight, unit, saturate(-nl));
    light.specular = renderLightLobeAt(toEye, toLight, unit, ggx * saturate(nl));
    light.coat = renderLightLobeAt(toEye, toLight, unit, coat * cnl);
    light.fuzz = renderLightLobeAt(toEye, toLight, unit, saturate(dot(context.fuzzNormal, toLight)));
    return light;
}

// Returns the radiance that leaves a surface toward `toEye` under a light, before any shadow. `context` is the
// surface's for `toEye`.
float3 renderOpenPbrDirect(RenderOpenPbrSurface surface, RenderOpenPbrContext context, float3 toEye,
    RenderOpenPbrLight light) {
    float3 n = surface.normal;
    float nv = context.nv;
    float3 toLight = light.diffuse.toLight;
    float nl = saturate(dot(n, toLight));

    // The base: the specular layer over the diffuse lobe, and the metal, mixed by the metalness.
    RenderOpenPbrBaseFresnel atHalf = renderOpenPbrBaseFresnel(surface, context.eta, light.specular.halfCosine);
    float3 specular =
        surface.specularColor * atHalf.dielectric * light.specular.radiance * context.dielectric.compensation;
    // The diffuse lobe is Lambert's, of base_color times base_weight, under what the specular layer does not reflect
    // toward the eye ("Glossy-diffuse": the base color is defined so that it is the diffuse albedo under the gloss).
    float3 diffuse = surface.baseColor * (1 - context.dielectric.total) * light.diffuse.radiance / kRenderPi;
    if (surface.diffuseRoughness > 0 || surface.subsurfaceWeight > 0 || surface.transmissionWeight > 0) {
        // The opaque base: the rough diffuse lobe and the subsurface's diffuse lobe, by the subsurface's weight. A thin
        // wall reflects half of the subsurface's light. The translucent base takes its weight of both. The rough lobe
        // is read at the diffuse lobe's direction.
        float3 rough = renderOrenNayar(surface.baseColor, surface.diffuseRoughness, nl, nv, dot(toEye, toLight));
        float3 under = surface.subsurfaceColor * (surface.thinWalled ? 0.5 : 1.0);
        float3 opaque = lerp(rough, under, surface.subsurfaceWeight) * (1 - surface.transmissionWeight);
        diffuse = opaque * (1 - context.dielectric.total) * light.diffuse.radiance / kRenderPi;
    }
    float3 metal = atHalf.metal * light.specular.radiance * context.metal.compensation;
    float3 base = lerp(specular + diffuse, metal, surface.metalness);

    // The coat over the base, about the coat's own normal.
    float3 coatLight = float3(0, 0, 0);
    if (surface.coatWeight > 0) {
        coatLight = renderFresnelDielectric(light.coat.halfCosine, surface.coatIor) * context.coat.compensation.x *
            light.coat.radiance;
    }
    float3 coated = surface.coatWeight * coatLight +
        renderOpenPbrCoatedBase(surface, context.coated, nl, context.coat.total.x) * base;

    // A light behind a thin wall: the half of the subsurface's light that the wall transmits ("Thin-walled mode"),
    // under the layers above it as the eye sees them.
    float through = surface.thinWalled ? surface.subsurfaceWeight * (1 - surface.transmissionWeight) : 0;
    if (through > 0) {
        float3 lobe = surface.subsurfaceColor * (0.5 * through / kRenderPi) * light.behind.radiance;
        float3 under = lobe * (1 - context.dielectric.total) * (1 - surface.metalness);
        coated += renderOpenPbrCoatedBase(surface, context.coated, context.coatNv, context.coat.total.x) * under;
    }

    // The fuzz over everything ("Fuzz": its albedo scaling leaves the color of what is under it). Its lobe is wide, so
    // it is read at the direction of the diffuse lobe about the fuzz's normal.
    float fuzz = context.fuzz;
    float3 fuzzed = float3(0, 0, 0);
    if (fuzz > 0) {
        float3 fuzzNormal = context.fuzzNormal;
        float value = renderFuzzLobe(fuzzNormal, surface.fuzzRoughness, toEye, light.fuzz.toLight,
            max(dot(fuzzNormal, toEye), 1e-4));
        fuzzed = surface.fuzzColor * fuzz * renderLightWide(light.fuzz, fuzzNormal, float3(value, value, value));
    }
    return fuzzed + (1 - fuzz) * coated;
}

// Returns the radiance that leaves a surface toward `toEye` under one light, for a light of unit irradiance on a plane
// that faces it, including the cosine of the light's angle to the normal. `context` is the surface's for `toEye`.
float3 renderOpenPbrBrdf(RenderOpenPbrSurface surface, RenderOpenPbrContext context, float3 toEye, float3 toLight) {
    return renderOpenPbrDirect(surface, context, toEye, renderOpenPbrLightFrom(surface, context, toEye, toLight));
}

// Returns the radiance that leaves a surface toward `toEye` under one light, as renderOpenPbrBrdf does with a context,
// for a caller that shades one light.
float3 renderOpenPbrBrdf(RenderOpenPbrSurface surface, float3 toEye, float3 toLight) {
    return renderOpenPbrBrdf(surface, renderOpenPbrPrepare(surface, toEye), toEye, toLight);
}

// The lobes of a surface under a light: the diffuse lobe, the base's specular lobe, the coat's, the diffuse lobe of a
// thin wall's back, and the fuzz's diffuse lobe.
struct RenderOpenPbrRequests : IRenderLightRequests {
    RenderOpenPbrSurface surface;
    RenderOpenPbrContext context;

    RenderLightRequest request(uint lobe) {
        float3 n = surface.normal;
        if (lobe == 1 && surface.specularAnisotropy > 0)
            return renderLightRequestGgxAnisotropic(n, context.baseAnisotropic);
        if (lobe == 1)
            return renderLightRequestGgx(n, context.baseLobe);
        if (lobe == 2 && surface.coatAnisotropy > 0)
            return renderLightRequestGgxAnisotropic(surface.coatNormal, context.coatAnisotropic);
        if (lobe == 2)
            return renderLightRequestGgx(surface.coatNormal, context.coatLobe);
        if (lobe == 3)
            return renderLightRequestDiffuse(-n);
        if (lobe == 4)
            return renderLightRequestDiffuse(context.fuzzNormal);
        return renderLightRequestDiffuse(n);
    }
};

// Returns a light of the scene as the lobes of a surface see it, for the eye along `toEye`. It asks only for the lobes
// that the surface has.
RenderOpenPbrLight renderOpenPbrLight(RenderOpenPbrSurface surface, RenderOpenPbrContext context, float3 toEye,
    RenderShadingLight light) {
    // The lobes that the surface lacks are not integrated, and gather nothing.
    RenderOpenPbrRequests requests = {surface, context};
    uint asked = 3;
    if (surface.coatWeight > 0)
        asked |= 4;
    if (surface.thinWalled && surface.subsurfaceWeight > 0)
        asked |= 8;
    if (context.fuzz > 0)
        asked |= 16;
    RenderLightLobe lobes[kRenderLightMaxLobes];
    renderLightLobes(light, toEye, requests, asked, lobes);
    RenderOpenPbrLight gathered;
    gathered.diffuse = lobes[0];
    gathered.specular = lobes[1];
    gathered.coat = lobes[2];
    gathered.behind = lobes[3];
    gathered.fuzz = lobes[4];
    return gathered;
}

// ---------------------------------------------------------------------------------------------------------------------
// Scattering
//
// What a tracer asks of the model (IRenderSurface's scattering, pr/render_surface.slang). The reflection is
// renderOpenPbrDirect's from one direction, the rasterizer's lobes and albedo scaling, so the two share it. A tracer
// follows what the rasterizer approximates:
//
// - The translucent base refracts by Walter et al.'s BTDF of specular_ior, times what the specular layer's Fresnel
//   equations pass at the refracted half vector, under the coat and the fuzz by the same albedo scaling as the
//   reflection. In thin-walled mode the light passes undeflected, as the reflection lobe of its mirror image
//   ("Thin-walled mode"). Dispersion refracts each channel by its own index.
// - A surface that is not thin-walled bounds the medium of transmission_color and transmission_depth, which absorbs
//   along the path that the tracer follows: mu_t = -ln(transmission_color) / transmission_depth ("Translucent base").
//   A depth of zero has no medium, and the color tints the refraction ("the interior medium is absent"). The medium's
//   scattering, transmission_scatter, is not traced: the medium absorbs its extinction.
// - Subsurface scattering is the diffuse lobe of subsurface_color, as the rasterizer draws it, which the specification
//   allows ("renderers may approximate the boundary BSDF via a diffuse lobe"). In thin-walled mode half is reflected
//   and half transmitted.
// - Inside the medium, the surface is the specular layer's interface alone: its reflection, with total internal
//   reflection, and the light that it refracts out.
//
// The sampling chooses a lobe by its albedo toward the eye, which the context holds, and the density is the mixture of
// the lobes' densities (Veach, "Robust Monte Carlo Methods for Light Transport Simulation", 1997, the one-sample model
// of section 9.2.4), as the specification's reduction to a mixture of lobes suggests.

// Returns the indices of refraction of red, green and blue: specular_ior, spread by the dispersion as
// renderOpenPbrTransmitted spreads them.
float3 renderOpenPbrIors(RenderOpenPbrSurface surface) {
    float ior = max(surface.specularIor, 1);
    float spread = surface.thinWalled ? 0 : (ior - 1) * 0.5 * surface.dispersion;
    return float3(ior - spread, ior, ior + spread);
}

// Returns true if the surface bounds the medium of its translucent base.
bool renderOpenPbrBoundsVolume(RenderOpenPbrSurface surface) {
    return !surface.thinWalled && surface.transmissionWeight > 0 && surface.specularIor > 1;
}

// Returns what the translucent base's boundary passes of the light it refracts, besides the Fresnel term: the
// transmission color where no medium absorbs it.
float3 renderOpenPbrBoundaryTint(RenderOpenPbrSurface surface) {
    if (surface.thinWalled || surface.transmissionDepth <= 0)
        return surface.transmissionColor;
    return float3(1, 1, 1);
}

// The lobes among which the model's scattering chooses, with the probability of each, which sum to 1.
struct RenderOpenPbrScatterLobes {
    float diffuse;      // the diffuse lobe about the normal, which also samples the fuzz
    float specular;     // the base's specular reflection
    float coat;         // the coat's reflection
    float behind;       // a thin wall's diffuse transmission
    float through;      // the translucent base's transmission
};

// Returns the probabilities of the lobes, each by its albedo toward the eye under the layers over it. A lobe that the
// surface has gets a share of no less than a fiftieth.
RenderOpenPbrScatterLobes renderOpenPbrScatterLobes(RenderOpenPbrSurface surface, RenderOpenPbrContext context) {
    float metal = surface.metalness;
    float over = (1 - context.fuzz) * (1 - surface.coatWeight * context.coat.total.x);
    float dielectric = renderBrdfLuminance(context.dielectric.total * surface.specularColor);
    float opaque = renderBrdfLuminance(context.opaque);
    RenderOpenPbrScatterLobes lobes;
    lobes.specular = max(over * lerp(dielectric, renderBrdfLuminance(context.metal.total), metal), 0.02);
    lobes.diffuse = max(over * (1 - metal) * (1 - surface.transmissionWeight) * opaque * (1 - dielectric) +
        context.fuzz, 0.02);
    lobes.coat = surface.coatWeight > 0 ? max(surface.coatWeight * context.coat.total.x, 0.02) : 0;
    lobes.behind = 0;
    if (surface.thinWalled && surface.subsurfaceWeight > 0) {
        lobes.behind = max(over * (1 - metal) * (1 - surface.transmissionWeight) * surface.subsurfaceWeight * 0.5 *
            renderBrdfLuminance(surface.subsurfaceColor), 0.02);
    }
    lobes.through = 0;
    if (surface.transmissionWeight > 0)
        lobes.through = max(over * (1 - metal) * surface.transmissionWeight * (1 - dielectric), 0.02);
    float sum = lobes.diffuse + lobes.specular + lobes.coat + lobes.behind + lobes.through;
    lobes.diffuse /= sum;
    lobes.specular /= sum;
    lobes.coat /= sum;
    lobes.behind /= sum;
    lobes.through /= sum;
    return lobes;
}

// Returns the distributions of the base's and the coat's specular lobes.
RenderGgxFrame renderOpenPbrSpecularFrame(RenderOpenPbrSurface surface, RenderOpenPbrContext context) {
    if (surface.specularAnisotropy > 0)
        return renderGgxFrameAnisotropic(surface.normal, context.baseAnisotropic);
    return renderGgxFrame(surface.normal, sqrt(context.baseLobe.alpha2));
}

RenderGgxFrame renderOpenPbrCoatFrame(RenderOpenPbrSurface surface, RenderOpenPbrContext context) {
    if (surface.coatAnisotropy > 0)
        return renderGgxFrameAnisotropic(surface.coatNormal, context.coatAnisotropic);
    return renderGgxFrame(surface.coatNormal, sqrt(context.coatLobe.alpha2));
}

// Returns the translucent base's light from `toLight`, behind the surface, toward `toEye`, from outside, times the
// cosine, before the layers over the base.
float3 renderOpenPbrThrough(RenderOpenPbrSurface surface, RenderOpenPbrContext context, float3 toEye, float3 toLight) {
    float3 n = surface.normal;
    RenderGgxFrame frame = renderGgxFrame(n, sqrt(context.baseLobe.alpha2));
    float3 tint = renderOpenPbrBoundaryTint(surface);
    if (!renderOpenPbrBoundsVolume(surface)) {
        float3 mirrored = renderMirrorThrough(n, toLight);
        float3 h = normalize(toEye + mirrored);
        float cosine = -dot(n, toLight);
        float passed = 1 - renderFresnelDielectric(saturate(dot(toEye, h)), context.eta);
        return tint * (passed * renderBrdfGgx(context.baseLobe, saturate(dot(n, h)), cosine) * cosine);
    }
    float3 iors = renderOpenPbrIors(surface);
    uint channels = surface.dispersion > 0 ? 3 : 1;
    float3 result = float3(0, 0, 0);
    for (uint c = 0; c < channels; ++c) {
        float ior = channels == 1 ? iors.y : iors[c];
        float3 m = renderGgxRefractionNormal(frame, toEye, toLight, 1, ior);
        float passed = 1 - renderFresnelDielectric(abs(dot(toEye, m)), context.eta);
        float value = passed * renderGgxRefraction(frame, toEye, toLight, 1, ior);
        if (channels == 1)
            result = float3(value, value, value);
        else
            result[c] = value;
    }
    return tint * result;
}

// Returns the scattering of light from `toLight` toward `toEye`, for an eye inside the medium, times the cosine. The
// normal faces the eye.
float3 renderOpenPbrScatterInside(RenderOpenPbrSurface surface, RenderOpenPbrContext context, float3 toEye,
    float3 toLight) {
    float3 n = surface.normal;
    float nl = dot(n, toLight);
    RenderGgxFrame frame = renderGgxFrame(n, sqrt(context.baseLobe.alpha2));
    float3 iors = renderOpenPbrIors(surface);
    uint channels = surface.dispersion > 0 ? 3 : 1;
    float3 result = float3(0, 0, 0);
    for (uint c = 0; c < channels; ++c) {
        float ior = channels == 1 ? iors.y : iors[c];
        float value;
        if (nl > 0) {
            float3 h = normalize(toEye + toLight);
            value = renderFresnelDielectric(saturate(dot(toEye, h)), 1 / ior) *
                renderBrdfGgx(context.baseLobe, saturate(dot(n, h)), nl) * nl;
        } else {
            float3 m = renderGgxRefractionNormal(frame, toEye, toLight, ior, 1);
            value = (1 - renderFresnelDielectric(abs(dot(toEye, m)), 1 / ior)) *
                renderGgxRefraction(frame, toEye, toLight, ior, 1);
        }
        if (channels == 1)
            result = float3(value, value, value);
        else
            result[c] = value;
    }
    return result;
}

// Returns the scattering of light from `toLight` toward `toEye` times the absolute cosine of `toLight` to the normal
// (IRenderSurface::scatterValue).
float3 renderOpenPbrScatter(RenderOpenPbrSurface surface, RenderOpenPbrContext context, float3 toEye, float3 toLight,
    bool inside) {
    if (inside)
        return renderOpenPbrScatterInside(surface, context, toEye, toLight);
    float3 color = renderOpenPbrBrdf(surface, context, toEye, toLight);
    if (dot(surface.normal, toLight) >= 0 || surface.transmissionWeight <= 0)
        return color;
    // The translucent base under the coat and the fuzz, as the eye sees them, as a thin wall's light from behind is.
    float3 base = renderOpenPbrThrough(surface, context, toEye, toLight) *
        (surface.transmissionWeight * (1 - surface.metalness));
    float3 coated = renderOpenPbrCoatedBase(surface, context.coated, context.coatNv, context.coat.total.x) * base;
    return color + (1 - context.fuzz) * coated;
}

// Returns the probability of reflection at the interface for an eye inside the medium.
float renderOpenPbrInsideReflection(RenderOpenPbrSurface surface, RenderOpenPbrContext context) {
    return clamp(renderFresnelDielectric(context.nv, 1 / renderOpenPbrIors(surface).y), 0.05, 0.95);
}

// Returns the density of the light's direction for renderOpenPbrScatterDirection's choice of numbers.
float renderOpenPbrScatterPdf(RenderOpenPbrSurface surface, RenderOpenPbrContext context, float3 toEye,
    float3 toLight, bool inside) {
    float3 n = surface.normal;
    RenderGgxFrame base = renderGgxFrame(n, sqrt(context.baseLobe.alpha2));
    float3 iors = renderOpenPbrIors(surface);
    if (inside) {
        float reflection = renderOpenPbrInsideReflection(surface, context);
        float refracted = renderGgxRefractionPdf(base, toEye, toLight, iors.y, 1);
        if (surface.dispersion > 0) {
            refracted = (renderGgxRefractionPdf(base, toEye, toLight, iors.x, 1) + refracted +
                renderGgxRefractionPdf(base, toEye, toLight, iors.z, 1)) / 3;
        }
        return reflection * renderGgxReflectionPdf(base, toEye, toLight) + (1 - reflection) * refracted;
    }
    RenderOpenPbrScatterLobes lobes = renderOpenPbrScatterLobes(surface, context);
    float pdf = lobes.diffuse * renderSampleCosinePdf(n, toLight) +
        lobes.specular * renderGgxReflectionPdf(renderOpenPbrSpecularFrame(surface, context), toEye, toLight);
    if (lobes.coat > 0)
        pdf += lobes.coat * renderGgxReflectionPdf(renderOpenPbrCoatFrame(surface, context), toEye, toLight);
    if (lobes.behind > 0)
        pdf += lobes.behind * renderSampleCosinePdf(-n, toLight);
    if (lobes.through > 0) {
        float through;
        if (renderOpenPbrBoundsVolume(surface)) {
            through = renderGgxRefractionPdf(base, toEye, toLight, 1, iors.y);
            if (surface.dispersion > 0) {
                through = (renderGgxRefractionPdf(base, toEye, toLight, 1, iors.x) + through +
                    renderGgxRefractionPdf(base, toEye, toLight, 1, iors.z)) / 3;
            }
        } else {
            through = renderGgxReflectionPdf(base, toEye, renderMirrorThrough(n, toLight));
        }
        pdf += lobes.through * through;
    }
    return pdf;
}

// Returns the index of refraction of the channel that `u`, from 0 to 1, chooses for a dispersed refraction.
float renderOpenPbrChannelIor(RenderOpenPbrSurface surface, float u) {
    float3 iors = renderOpenPbrIors(surface);
    if (surface.dispersion <= 0)
        return iors.y;
    return u < 1.0 / 3.0 ? iors.x : (u < 2.0 / 3.0 ? iors.y : iors.z);
}

// Returns a direction of light that the scattering chooses for three numbers from 0 to 1, or zero for none.
float3 renderOpenPbrScatterDirection(RenderOpenPbrSurface surface, RenderOpenPbrContext context, float3 toEye,
    float3 random, bool inside) {
    float3 n = surface.normal;
    RenderGgxFrame base = renderGgxFrame(n, sqrt(context.baseLobe.alpha2));
    float u = random.z;
    if (inside) {
        float reflection = renderOpenPbrInsideReflection(surface, context);
        if (u < reflection)
            return renderGgxSampleReflection(base, toEye, random.xy);
        float ior = renderOpenPbrChannelIor(surface, (u - reflection) / (1 - reflection));
        return renderGgxSampleRefraction(base, toEye, ior, 1, random.xy);
    }
    RenderOpenPbrScatterLobes lobes = renderOpenPbrScatterLobes(surface, context);
    if (u < lobes.diffuse)
        return renderSampleCosine(n, random.xy);
    u -= lobes.diffuse;
    if (u < lobes.specular)
        return renderGgxSampleReflection(renderOpenPbrSpecularFrame(surface, context), toEye, random.xy);
    u -= lobes.specular;
    if (u < lobes.coat)
        return renderGgxSampleReflection(renderOpenPbrCoatFrame(surface, context), toEye, random.xy);
    u -= lobes.coat;
    if (u < lobes.behind)
        return renderSampleCosine(-n, random.xy);
    u -= lobes.behind;
    if (lobes.through <= 0)
        return float3(0, 0, 0);
    if (renderOpenPbrBoundsVolume(surface)) {
        float ior = renderOpenPbrChannelIor(surface, saturate(u / lobes.through));
        return renderGgxSampleRefraction(base, toEye, 1, ior, random.xy);
    }
    float3 reflected = renderGgxSampleReflection(base, toEye, random.xy);
    return dot(reflected, n) > 0 ? renderMirrorThrough(n, reflected) : float3(0, 0, 0);
}

// Returns what the translucent base passes straight through toward `toEye` (IRenderSurface::scatterThrough): what the
// specular layer's Fresnel equations pass at the eye's angle, tinted at the boundary, under the coat and the fuzz. From
// inside the medium, the interface's alone.
float3 renderOpenPbrScatterThrough(RenderOpenPbrSurface surface, RenderOpenPbrContext context, bool inside) {
    if (surface.transmissionWeight <= 0)
        return float3(0, 0, 0);
    if (inside) {
        float passed = 1 - renderFresnelDielectric(context.nv, 1 / renderOpenPbrIors(surface).y);
        return float3(passed, passed, passed);
    }
    float3 base = renderOpenPbrBoundaryTint(surface) * (surface.transmissionWeight * (1 - surface.metalness) *
        (1 - renderFresnelDielectric(context.nv, context.eta)));
    return (1 - context.fuzz) *
        renderOpenPbrCoatedBase(surface, context.coated, context.coatNv, context.coat.total.x) * base;
}

// Returns the medium of the translucent base.
RenderScatterMedium renderOpenPbrScatterMedium(RenderOpenPbrSurface surface) {
    RenderScatterMedium medium;
    medium.bounds = renderOpenPbrBoundsVolume(surface);
    medium.absorption = float3(0, 0, 0);
    if (medium.bounds && surface.transmissionDepth > 0)
        medium.absorption = -log(max(surface.transmissionColor, 1e-6)) / surface.transmissionDepth;
    return medium;
}

// OpenPBR is a shading model: the surface lights itself, with the library's interface.
extension RenderOpenPbrSurface : IRenderSurface {
    typedef RenderOpenPbrContext Context;

    // What the layers reflect toward the eye, which no light changes.
    Context prepare(float3 toEye) {
        return renderOpenPbrPrepare(this, toEye);
    }

    // One light's part: the model's lobes under the light, as the library integrates each over the light's shape, times
    // the light's visibility.
    float3 directRadiance(Context context, float3 toEye, RenderShadingLight light) {
        return renderOpenPbrDirect(this, context, toEye, renderOpenPbrLight(this, context, toEye, light)) *
            light.visibility;
    }

    // Returns the radiance that leaves the surface toward `toEye` under the light of its surroundings, dimmed by the
    // surface's occlusion. Each lobe's single bounce reflects the surroundings about the mirror direction, filtered for
    // the lobe's roughness, and the light of its further bounces and of the diffuse lobe is the surroundings' diffuse
    // light, as the library's Pbr model divides them.
    float3 indirectRadiance<A : IRenderSurroundings>(Context context, float3 toEye, A surroundings) {
        float3 n = this.normal;
        float3 mirrored = reflect(-toEye, n);
        float3 irradiance = surroundings.irradiance(n);

        float3 radiance = surroundings.radiance(mirrored, context.roughness);
        if (this.specularAnisotropy > 0) {
            float3 bent = renderBrdfBentNormal(n, context.baseAnisotropic.bitangent, toEye, this.specularAnisotropy,
                context.roughness);
            radiance = surroundings.radiance(reflect(-toEye, bent), context.roughness);
        }
        RenderOpenPbrAlbedo dielectric = context.dielectric;
        RenderOpenPbrAlbedo metal = context.metal;
        float3 specular = this.specularColor * (dielectric.single * radiance + (dielectric.total - dielectric.single) *
            irradiance);
        float3 diffuse = this.baseColor * (1 - dielectric.total) * irradiance;
        if (this.diffuseRoughness > 0 || this.subsurfaceWeight > 0 || this.transmissionWeight > 0) {
            // Under the specular layer: the opaque base's two diffuse lobes, and in the translucent base's part the
            // light from behind the surface. A thin wall passes half of the subsurface's light from its far side.
            float3 rough = renderOrenNayarAlbedo(this.baseColor, this.diffuseRoughness, context.nv) * irradiance;
            float3 under = this.subsurfaceColor * irradiance;
            if (this.thinWalled)
                under = this.subsurfaceColor * 0.5 * (irradiance + surroundings.irradiance(-n));
            float3 opaque = lerp(rough, under, this.subsurfaceWeight);
            if (this.transmissionWeight > 0) {
                float3 transmitted = renderOpenPbrTransmitted(this, toEye, context.roughness, surroundings) *
                    renderOpenPbrTransmittance(this);
                opaque = lerp(opaque, transmitted, this.transmissionWeight);
            }
            diffuse = opaque * (1 - dielectric.total);
        }
        float3 base = lerp(specular + diffuse, metal.single * radiance + (metal.total - metal.single) * irradiance,
            this.metalness);

        RenderOpenPbrAlbedo coat = context.coat;
        float3 coatMirror = this.coatNormal;
        if (this.coatAnisotropy > 0) {
            coatMirror = renderBrdfBentNormal(this.coatNormal, context.coatAnisotropic.bitangent, toEye,
                this.coatAnisotropy, this.coatRoughness);
        }
        float3 coatLight =
            coat.single.x * surroundings.radiance(reflect(-toEye, coatMirror), this.coatRoughness) +
            (coat.total.x - coat.single.x) * irradiance;
        float3 coated = this.coatWeight * coatLight +
            renderOpenPbrCoatedBase(this, context.coated, context.coatNv, coat.total.x) * base;

        float fuzz = context.fuzz;
        return (this.fuzzColor * fuzz * irradiance + (1 - fuzz) * coated) * this.occlusion;
    }

    // Returns the radiance that the surface emits toward `toEye`. The emission lies under the coat, which tints it by
    // its absorption and passes what its interface does not reflect at the eye's angle ("Emission"), so a coated
    // emitter darkens toward its silhouette.
    override float3 emittedRadiance(Context context, float3 toEye) {
        float3 coated = this.coatColor * (1 - context.coatFresnel);
        return this.emission * lerp(float3(1, 1, 1), coated, this.coatWeight);
    }

    // The model's scattering, which shares renderOpenPbrDirect's reflection.
    override float3 scatterValue(Context context, float3 toEye, float3 toLight, bool inside) {
        return renderOpenPbrScatter(this, context, toEye, toLight, inside);
    }

    override float scatterPdf(Context context, float3 toEye, float3 toLight, bool inside) {
        return renderOpenPbrScatterPdf(this, context, toEye, toLight, inside);
    }

    override float3 scatterDirection(Context context, float3 toEye, float3 random, bool inside) {
        return renderOpenPbrScatterDirection(this, context, toEye, random, inside);
    }

    override float3 scatterThrough(Context context, float3 toEye, bool inside) {
        return renderOpenPbrScatterThrough(this, context, inside);
    }

    override RenderScatterMedium scatterMedium(Context context) {
        return renderOpenPbrScatterMedium(this);
    }
}

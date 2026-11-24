// The surroundings of a shaded point that the library's renderers build (IRenderSurroundings, pr/render_surface.slang):
// the scene's environment, the light of a probe volume where the frame has one, and the scene behind a surface where
// the pass has it.
//
// This file declares no slot of its own. A pipeline gives the slots of the files that it includes.

#pragma once

#include "pr/render_behind.slang"
#include "pr/render_environment.slang"
#include "pr/render_probes.slang"
#include "pr/render_surface.slang"

// The surroundings of a point: the environment, as a probe volume sees it from the point where the frame has a volume.
//
// Without a volume, the point sees the environment from every direction, with nothing in the way.
//
// With a volume, the diffuse light is the volume's (renderProbeCageRead), which holds what the scene's surfaces send
// and the environment where the probes see it. The light of a direction is the environment's, occluded by what the
// probes know. A probe's map holds, beside its irradiance E, the cosine-weighted part V of its rays that reach the
// environment. About a direction d, the radiance that arrives is then the environment's where it is seen, and the
// scene's elsewhere:
//
//     L(d) = V(d) Lenv(d) + (1 - V(d)) Lscene(d)
//
// The irradiance about d splits the same way: E(d) = V(d) Eenv(d) + (1 - V(d)) Lscene(d), with every irradiance divided
// by pi. So the scene's part is E(d) - V(d) Eenv(d), and
//
//     L(d) = V(d) Lenv(d) + max(E(d) - V(d) Eenv(d), 0).
//
// Lenv is the environment filtered for the lobe's roughness, and Eenv is its diffuse light about d. The split assumes
// that the environment's light is no brighter where the probes see it than where they do not. Its failure cases are
// those of a cosine lobe standing in for a narrow one: a smooth surface reflects the room as a blur of the irradiance,
// with no detail; an opening that fills a small part of the lobe is spread over the whole lobe; the probes see from
// their own places, so a reflection of something that stands between the point and the probes is missed. Outside a
// volume, and with V = 1 in the open, it is the environment's light exactly.
struct RenderSurroundings : IRenderSurroundings {
    PrRenderEnvironmentRecord environment;
    PrRenderBehindRecord sceneBehind;       // the scene behind the surfaces that read it, or a record of none
    PrRenderCameraRecord camera;            // the camera whose view the scene behind is
    PrRenderProbeRecord probes;             // a probe volume, or a record of none

    RenderProbeCage cage;                   // the probes about the point, if there is a volume

    float3 irradiance(float3 normal) {
        float3 environmentLight = renderEnvironmentIrradiance(environment, normal);
        if (probes.countX == 0)
            return environmentLight;
        RenderProbeLight light = renderProbeCageRead(probes, cage, normal);
        return lerp(environmentLight, light.irradiance, light.weight);
    }

    float3 radiance(float3 direction, float roughness) {
        float3 environmentLight = renderEnvironmentRadiance(environment, direction, roughness);
        if (probes.countX == 0 || (probes.flags & kPrRenderProbeNoSpecular) != 0)
            return environmentLight;
        RenderProbeLight light = renderProbeCageRead(probes, cage, direction);
        float3 scene = max(light.irradiance - light.visibility * renderEnvironmentIrradiance(environment, direction), 0);
        return lerp(environmentLight, light.visibility * environmentLight + scene, light.weight);
    }

    // The scene behind the surface where the pass has it, and else the light of the direction.
    float3 behind(float3 point, float3 direction, float roughness) {
        if (renderBehindAvailable(sceneBehind))
            return renderBehind(sceneBehind, camera, point, roughness);
        return radiance(direction, roughness);
    }
}

// Returns the surroundings of a point of a surface, at `inputs`, which the eye sees along `toEye`, in a pass that draws
// the view of `camera`, lit by `probes` or by no volume.
RenderSurroundings renderSurroundings(PrRenderEnvironmentRecord environment, PrRenderBehindRecord behind,
    PrRenderCameraRecord camera, PrRenderProbeRecord probes, RenderSurfaceInputs inputs, float3 toEye) {
    RenderSurroundings surroundings;
    surroundings.environment = environment;
    surroundings.sceneBehind = behind;
    surroundings.camera = camera;
    surroundings.probes = probes;
    surroundings.cage = renderProbeCage(probes, inputs.position, inputs.geometricNormal, toEye);
    return surroundings;
}

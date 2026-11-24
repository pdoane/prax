// The contract between a kind of content's geometry and the passes that draw it: the third interface of a shader set,
// beside a material type (IRenderMaterial) and a shading model (IRenderSurface, pr/render_surface.slang).
//
// A geometry is a structure that implements IRenderGeometry. It owns a draw's vertex stage, and what a point of its
// surface offers a material at a fragment: the point's inputs, and the attributes that a material's type declares,
// which the build fills from the geometry's point by their semantics (IRenderGeometryPoint). A renderer's pass writes
// generic functions once, and its build instantiates the pass's entry points for each of the set's geometries and each
// material type that they draw (pr_render_pass_shaders). lib/render's mesh geometry, of instances of meshes, is one:
// the build makes one for each layout of the set's attributes, which fetches that layout (render_mesh.slang). A set
// adds others with GEOMETRY (pr_render_shaders).
//
// A draw's push data is its content's (PrRenderDrawPush), which the geometry reads, and nothing of the renderer is in
// it: the renderer's view and its frame are in its uniforms, which the frame functions give (pr/render_frame.slang).
//
// A geometry that also implements IRenderGeometryTriangles can say what a pixel shows of one of its triangles away from
// the draw, which a renderer that shades each pixel once from the triangle it shows needs. A renderer draws a geometry
// that cannot with no such pass.

#pragma once

#include "pr/gpu.slang"
#include "pr/render_lights.slang"
#include "pr/render_scene.slang"
#include "pr/render_surface.slang"

// The push data of a draw: its content's words, which its geometry reads.
PR_GPU_PUSH(PrRenderDrawPush, renderPush);

// A point of a geometry's surface at a fragment, which a pass that draws depth tests a masked material's alpha at.
interface IRenderPoint {
    // Returns the alpha of `material` at the point of its surface that `inputs` describe.
    float alpha(PrRenderMaterialRecord material, RenderSurfaceInputs inputs);
}

// The attributes that a point of a geometry's surface gives a material, by semantic and set. A material's attribute
// that the point does not give has its value where a vertex lacks it (RenderVertex).
interface IRenderGeometryPoint {
    // Writes the set `set` of texture coordinates, with their derivatives, to `value`, and returns true if the point
    // has it.
    bool texCoordSet(uint set, out RenderTexCoord value);

    // Writes the set `set` of colors, linear, to `value`, and returns true if the point has it.
    bool colorSet(uint set, out float4 value);
}

// A geometry: the vertex stage of its draws, and the point of its surface at a fragment.
interface IRenderGeometry {
    // What the vertex stage takes, with its semantics or attributes (PR_GPU_ATTRIBUTE), and what it hands to the
    // rasterizer, with SV_Position.
    associatedtype Vertex;
    associatedtype Varyings;

    // A point of the surface at a fragment.
    associatedtype Point : IRenderGeometryPoint;

    // Returns what a vertex of the push data's draw carries, at its place in the frame's view (renderFrameView).
    static Varyings vertex(Vertex vertex);

    // Returns the point of the surface that a fragment shows, on its front face if `isFront`. A fragment shader calls
    // both before any branch, since they may take derivatives.
    static RenderSurfaceInputs inputs(Varyings varyings, bool isFront);
    static Point point(Varyings varyings);
}

// What a vertex of a triangle carries to a pass that records which triangle each pixel shows: its place, and the words
// that name the triangle to the geometry, which the pass stores with the content that drew it.
struct RenderTriangleVaryings {
    float4 clip : SV_Position;
    nointerpolation uint draw : TEXCOORD6;
    nointerpolation uint triangle : TEXCOORD7;
};

// Where a ray meets a triangle (pr/gpu_ray.slang's PrGpuRayHit), and the ray's differentials: the rays one step away
// along two directions, as their origins and directions less the ray's own. A camera's ray steps one pixel to the right
// and one pixel down (renderRayCameraPoint). Texture coordinates take their derivatives from the steps, as a fragment's
// take theirs from its neighbors.
struct RenderRayPoint {
    float2 barycentrics;    // the weights of the triangle's second and third corners
    bool isFront;           // the ray meets the triangle's front face
    float3 origin;
    float3 direction;
    float3 originDx;
    float3 directionDx;
    float3 originDy;
    float3 directionDy;
};

// A geometry whose triangles a pass can find again from the words that its vertex stage gave them.
interface IRenderGeometryTriangles : IRenderGeometry {
    // What the geometry finds at a pixel of a triangle, which its point is computed from.
    associatedtype Corners;

    // Returns what the vertex `id` of a draw that is not indexed and starts at vertex zero carries, in the frame's
    // view.
    static RenderTriangleVaryings triangleVertex(uint id);

    // Returns the point of the surface that the pixel at `pixel` of the camera's target shows of the triangle that
    // `draw` and `triangle` name, and writes what the point is computed from to `corners`. `words` are the content's
    // (PrRenderContent), for the view.
    static RenderSurfaceInputs triangleInputs(uint4 words, uint draw, uint triangle, float2 pixel,
        out Corners corners);

    // Returns the point of the surface where a ray meets the triangle that `draw` and `triangle` name, at `point`, and
    // writes what the point is computed from to `corners`, with the derivatives of its weights by the ray's steps.
    // `words` are the content's (PrRenderContent).
    static RenderSurfaceInputs triangleRayInputs(uint4 words, uint draw, uint triangle, RenderRayPoint point,
        out Corners corners);

    // Returns the point of the surface at `corners`, with the derivatives of its texture coordinates by the pixel.
    static Point trianglePoint(Corners corners);
}

// A pass's own work on the surface of a point, which the build's dispatch over the material types calls with the
// surface of each type's shading model (IRenderTriangles::visit). A pass that shades by other means than renderShade,
// such as a tracer that asks a model for its scattering, implements it.
interface IRenderSurfaceVisitor {
    // What the work returns.
    associatedtype Result;

    // Returns the work's result for `surface`, the surface of the material of the point that `inputs` describe, whose
    // emission is in luminance times `emission` (renderMaterialEmission).
    Result visit<S : IRenderSurface>(S surface, RenderSurfaceInputs inputs, float emission);
}

// A kind of geometry as a pass that finds a pixel's triangle calls it, which the build writes for each kind that has
// triangles (pr_render_pass_shaders' TRIANGLES groups): the triangle's vertex stage, its point, and the alpha and the
// radiance of its material there toward `toEye`, shaded by the lights and the surroundings that the pass gives, or a
// pass's own work on its surface.
interface IRenderTriangles {
    associatedtype Corners;
    static RenderTriangleVaryings vertex(uint id);
    static RenderSurfaceInputs inputs(uint4 words, uint draw, uint triangle, float2 pixel, out Corners corners);
    static RenderSurfaceInputs rayInputs(uint4 words, uint draw, uint triangle, RenderRayPoint point,
        out Corners corners);
    static float alpha(PrRenderMaterialRecord material, RenderSurfaceInputs inputs, Corners corners);
    static float4 radiance<L : IRenderLights, A : IRenderSurroundings>(PrRenderMaterialRecord material,
        RenderSurfaceInputs inputs, Corners corners, float3 toEye, L lights, A surroundings);
    static V.Result visit<V : IRenderSurfaceVisitor>(PrRenderMaterialRecord material, RenderSurfaceInputs inputs,
        Corners corners, V visitor);
}

// Returns a set of texture coordinates that a fragment interpolates, with the fine derivatives that a material samples
// by. A fragment shader calls it before any branch.
RenderTexCoord renderVaryingTexCoord(float2 value) {
    RenderTexCoord coordinates;
    coordinates.value = value;
    coordinates.dx = prGpuDdxFine(value);
    coordinates.dy = prGpuDdyFine(value);
    return coordinates;
}

// The weights of a triangle's corners at a pixel, their derivatives across one pixel to the right (`weightsDx`) and one
// pixel down (`weightsDy`), and whether the pixel shows the triangle's front face.
struct RenderTrianglePoint {
    float3 weights;
    float3 weightsDx;
    float3 weightsDy;
    bool isFront;
};

// Returns the weights of a triangle's corners at a pixel of the camera's view, which interpolate a value over the
// triangle in the world, and the derivatives of those weights by the pixel. `pixel` is the pixel's center in the
// target. A triangle faces front if its corners run counterclockwise in the target, with y up, or clockwise if
// `mirrored`.
//
// The weights follow from the corners' positions in clip space. Each corner's weight in the target is linear in the
// pixel, and so is that weight over the corner's w, which is q below. The three q over their sum are the weights that
// are correct for perspective. The change of q across one pixel is therefore one value over the whole triangle.
//
// The derivative of a weight is the exact one at the pixel's center: by the quotient rule, the change of q less the
// weight times the change of the sum, over the sum. A draw's fragment shader takes a difference between two pixels
// instead (prGpuDdxFine), which is another number where perspective bends the weights within one pixel.
RenderTrianglePoint renderTrianglePoint(float3 corner0, float3 corner1, float3 corner2, float2 pixel, bool mirrored) {
    PrRenderCameraRecord camera = renderFrameCamera();
    float4 clip0 = renderClipPoint(camera.view, corner0);
    float4 clip1 = renderClipPoint(camera.view, corner1);
    float4 clip2 = renderClipPoint(camera.view, corner2);
    float3 inverseW = 1 / float3(clip0.w, clip1.w, clip2.w);
    float2 p0 = clip0.xy * inverseW.x;
    float2 p1 = clip1.xy * inverseW.y;
    float2 p2 = clip2.xy * inverseW.z;
    // The target's y runs down, and clip space's runs up.
    float2 extent = camera.targetExtent.xy;
    float2 p = float2(pixel.x / extent.x * 2 - 1, 1 - pixel.y / extent.y * 2);
    float2 perPixel = float2(2 / extent.x, -2 / extent.y);

    float2 e1 = p1 - p0;
    float2 e2 = p2 - p0;
    float2 d = p - p0;
    float inverseArea = 1 / (e1.x * e2.y - e2.x * e1.y);
    float w1 = (d.x * e2.y - e2.x * d.y) * inverseArea;
    float w2 = (e1.x * d.y - d.x * e1.y) * inverseArea;
    // The gradients of the second and the third corner's weight in the target, by clip space's x and y.
    float2 g1 = float2(e2.y, -e2.x) * inverseArea;
    float2 g2 = float2(-e1.y, e1.x) * inverseArea;
    float3 q = float3(1 - w1 - w2, w1, w2) * inverseW;
    float3 qDx = float3(-g1.x - g2.x, g1.x, g2.x) * inverseW * perPixel.x;
    float3 qDy = float3(-g1.y - g2.y, g1.y, g2.y) * inverseW * perPixel.y;
    float sum = q.x + q.y + q.z;
    float sumDx = qDx.x + qDx.y + qDx.z;
    float sumDy = qDy.x + qDy.y + qDy.z;
    RenderTrianglePoint point;
    point.weights = q / sum;
    point.weightsDx = (qDx - point.weights * sumDx) / sum;
    point.weightsDy = (qDy - point.weights * sumDy) / sum;
    // The sign of this determinant is the winding of the corners in the target, and stays right for a triangle that
    // reaches behind the camera, whose corners there have a negative w.
    float winding = dot(clip0.xyw, cross(clip1.xyw, clip2.xyw));
    point.isFront = (winding > 0) != mirrored;
    return point;
}

// Returns the weights of a triangle's corners where the line origin + t * direction meets the triangle's plane.
float3 renderTriangleWeightsAt(float3 corner0, float3 corner1, float3 corner2, float3 origin, float3 direction) {
    float3 e1 = corner1 - corner0;
    float3 e2 = corner2 - corner0;
    float3 p = cross(direction, e2);
    float inverse = 1 / dot(e1, p);
    float3 s = origin - corner0;
    float u = dot(s, p) * inverse;
    float v = dot(direction, cross(s, e1)) * inverse;
    return float3(1 - u - v, u, v);
}

// Returns the weights of a triangle's corners where a ray meets it, and their derivatives by the ray's steps: the
// differences of the weights where the stepped rays meet the triangle's plane, which are those of a pixel's neighbors
// for a camera's ray (Igehy, Tracing Ray Differentials, 1999).
RenderTrianglePoint renderRayTrianglePoint(float3 corner0, float3 corner1, float3 corner2, RenderRayPoint point) {
    RenderTrianglePoint out;
    out.weights = float3(1 - point.barycentrics.x - point.barycentrics.y, point.barycentrics);
    out.weightsDx = renderTriangleWeightsAt(corner0, corner1, corner2, point.origin + point.originDx,
        point.direction + point.directionDx) - out.weights;
    out.weightsDy = renderTriangleWeightsAt(corner0, corner1, corner2, point.origin + point.originDy,
        point.direction + point.directionDy) - out.weights;
    out.isFront = point.isFront;
    return out;
}

// Returns the ray that a camera sees at `pixel`, the center of a pixel of its target, as a point of a hit with the
// differentials of the pixel's neighbors to the right and below. The direction is not of unit length.
RenderRayPoint renderRayCameraPoint(PrRenderCameraRecord camera, float2 pixel) {
    float2 extent = camera.targetExtent.xy;
    float2 p = float2(pixel.x / extent.x * 2 - 1, 1 - pixel.y / extent.y * 2);
    float3 x = float3(camera.backgroundRay[0].x, camera.backgroundRay[1].x, camera.backgroundRay[2].x);
    float3 y = float3(camera.backgroundRay[0].y, camera.backgroundRay[1].y, camera.backgroundRay[2].y);
    float3 z = float3(camera.backgroundRay[0].z, camera.backgroundRay[1].z, camera.backgroundRay[2].z);
    RenderRayPoint point;
    point.barycentrics = float2(0, 0);
    point.isFront = true;
    point.origin = camera.position.xyz;
    point.direction = x * p.x + y * p.y + z;
    point.originDx = float3(0, 0, 0);
    point.originDy = float3(0, 0, 0);
    point.directionDx = x * (2 / extent.x);
    point.directionDy = y * (-2 / extent.y);
    return point;
}

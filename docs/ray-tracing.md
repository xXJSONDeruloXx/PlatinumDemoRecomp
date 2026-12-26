# Ray tracing in this port

How rays could light the demo, what the game already offers for it, and in which order it would be built.

**Status: a design.** No released version traces rays yet. What is said about the game below was read from its shaders
with [`tools/re/shaders.py`](../tools/re/shaders.py) and from recordings of what it draws.

## How the game is lit

The demo draws its opaque surfaces into a G-buffer first and lights them afterwards. The passes that matter, with the
names the engine itself gives them:

| Pass | What it does | What rays could do instead |
|---|---|---|
| `SAOComputeAO_Temporal` | Darkens corners, judged from the depth of the picture | Trace short rays into the scene |
| `LightDirectionLight main_shadow_only` | Shadow of the sun from four shadow maps | One ray to the sun per pixel |
| `SSR_raytraceCS`, `SSR_temporal` | Reflections of what is on the screen | Reflections of the whole scene |
| `LightAmbientDiffuse`, `LightAmbientSpecular` | Light from the surroundings, stored in probes | Light that bounces |
| `LightClusterCS`, `LightPointLight`, `LightSpotLight` | Lamps, sorted into a grid. Few of them cast shadows | A shadow for each lamp |

The executable also holds shaders for lighting based on points, `PBGIShaders`, and one of them is called
`renderRaytrace`. They were never used in the recorded playthroughs.

## The scene

Rays need the triangles of the scene in one common space, and a console game never collects them. The port has to.

Decoding each material by hand is no way: the recorded playthrough used 227 vertex shaders of materials. They move
characters by their bones, bend grass in the wind, and place copies of the same object. But the game's own shaders know
how to do all of that, so the port can let them:

1. Take the draws for the four shadow maps of the sun. They cover what is beside and behind the camera too.
2. Run each once more with its own vertex shader, and capture the positions it puts out (`VK_EXT_transform_feedback`).
   They are as the sun sees them, whatever the shader did to get there.
3. Build an acceleration structure for each map from them (`VK_KHR_acceleration_structure`).
4. The sun has no perspective, so a plain matrix leads back from its view to that of the camera. Each structure is placed
   with the inverse of the matrix that the game's shadow pass has in its constants (`shadowProjMatrix0` to `3`).

No material has to be understood for this, and no object has to be found again in the next frame.

Surfaces with holes, like leaves, need care: their pixel shaders decide where the holes are. A first version leaves them
to the game's own shadows. Later, their texture can be looked up when a ray hits one.

What never moves only has to be built once. Its vertex shader uses no bones and no wind, which the port can tell from the
data that the shader reads.

## Steps

Each step works on its own and is an option in the settings.

1. **Ambient occlusion.** The smallest step: only distances matter, no materials. It replaces the result of
   `SAOComputeAO_Temporal`, and the rest of the frame stays as it is.
2. **Shadows of the sun.** Soft with distance, without the stairs and gaps of shadow maps.
3. **Reflections.** Where a ray hits something on the screen, its color can be taken from there. Elsewhere the material
   is needed: textures and constants of each draw have to be kept with its triangles.
4. **Bounced light.** With materials known, diffuse rays replace the light probes.
5. **Path tracing.** All light comes from rays, and the game's lighting passes are skipped. It needs every lamp, which
   the game keeps in lists (`PointLightParameter`, `SpotLightParameter`) with position, color, range and cone.

## Removing the noise

A few rays per pixel give a noisy picture.

**DLSS Ray Reconstruction** cleans and upscales it in one go, in place of DLSS Super Resolution. It asks for more than the
port feeds DLSS today, but the G-buffer has all of it: the diffuse and specular colors of the surface, normals, roughness,
depth and motion. Two things need work:

- It expects lighting that no other filter has touched, so the game's own temporal filters have to be off for the parts
  that rays replace.
- It is a file of its own, `nvngx_dlssd.dll`, under the same license as DLSS. It would be downloaded in the same way.

**Other graphics cards** need a filter that is part of the port. Ambient occlusion and shadows can go through a temporal
and spatial filter, as [AMD's FidelityFX Denoiser](https://gpuopen.com/fidelityfx-denoiser/) does it. The game's motion
data is reliable: DLSS and FSR already depend on it.

## What it costs

The capture runs the vertex work of the shadow maps once more, and the structure for moving things is built anew in every
frame. The city is already held back by the processor, so the extra draws hurt most there. They can be cut down by
keeping what doesn't move.

A graphics card with `VK_KHR_ray_query` is required: NVIDIA RTX, AMD Radeon RX 6000 or newer, or Intel Arc.

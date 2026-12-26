# Ray tracing in this port

How rays light the demo, how that works without the game knowing about it, and what could come next.

**Status:** the shadow of the sun, ambient occlusion, reflections and light that bounces once are traced when *Ray
tracing* is on in the Picture tab of the settings, or after pressing F9 in the game. It is off by default. Path tracing
is a design.

Each kind has a level of its own, which is the number of rays for each pixel:

| Level | Off | Low | Medium | High | Ultra |
|---|---|---|---|---|---|
| Rays | The game's own | 1 | 2 | 4 | 8 |

More rays mean less noise, and less that the filter has to smooth away.

| The game's own | Traced |
|---|---|
| ![Shadow map](images/rays-off.jpg) | ![Rays](images/rays-on.jpg) |

What changes:

- **Shadows get softer with distance**, as real ones do. The sun is a disc and not a point, so a branch high above leaves
  a wide, soft edge, and a foot on the ground a sharp one. The game blurs all of them by about the same amount.
- **Corners darken because of what is really there.** The game judges from the depth of the picture alone, and can't know
  what is behind a thing or beside the screen.
- **Reflections don't end with the picture.** The game can only mirror what is on the screen. With rays, a cliff or a
  crystal stays in the water when you look down and it leaves the screen.
- **Lit surfaces light up what is around them**, in their own color.

| The game's own | Traced |
|---|---|
| ![Reflections of the screen](images/reflections-off.jpg) | ![Traced reflections](images/reflections-on.jpg) |

## How the game is lit

The demo draws its opaque surfaces into a G-buffer first and lights them afterwards. The passes that matter, with the
names the engine itself gives them:

| Pass | What it does | With rays | |
|---|---|---|---|
| `SAOComputeAO_Temporal` | Darkens corners, judged from the depth of the picture | Short rays into the scene | done |
| `LightDirectionLight main_shadow_only` | Shadow of the sun from three shadow maps | Rays to the sun | done |
| `SSR_raytraceCS`, `SSR_temporal` | Reflections of what is on the screen | Reflections of the whole scene | done |
| `LightAmbientDiffuse`, `LightAmbientSpecular` | Light from the surroundings, stored in probes | Light that bounces once, on top of the probes | done |
| `LightClusterCS`, `LightPointLight`, `LightSpotLight` | Lamps, sorted into a grid. Few of them cast shadows | A shadow for each lamp | |

The executable also holds shaders for lighting based on points, `PBGIShaders`, and one of them is called
`renderRaytrace`. They were never used in the recorded playthroughs.

## Where the triangles come from

Rays need the triangles of the scene in one common space, and a console game never collects them.

Decoding each material by hand is no way: the recorded playthrough used 227 vertex shaders of materials. They move
characters by their bones, bend grass in the wind, and place copies of the same object. But the game's own shaders know
how to do all of that, so the port lets them. [`ray_tracer.cpp`](../runtime/src/port/ray_tracer.cpp) does this in every
frame:

1. **Capture.** The game draws the scene into three shadow maps, for areas of growing size around the camera. They cover
   what is beside and behind it too. Each of these draws is repeated with its own vertex shader and without a picture, and
   the positions that come out are kept (`VK_EXT_transform_feedback`). In the forest that is more than four million
   vertices.
2. **Build.** The triangles of each map become an acceleration structure (`VK_KHR_acceleration_structure`).
3. **Place.** The sun has no perspective, so a plain matrix leads from its view back to the world. The game has it in the
   constants of its shadow pass, and each structure is placed with it.
4. **Trace.** [`ray_tracing.comp`](../runtime/src/video_core/host_shaders/ray_tracing.comp) sends rays to the sun and
   around the surface for each pixel (`VK_KHR_ray_query`), four of each unless you choose another level.
5. **Hand over.** The filtered result goes into the images that the game's passes would have written. The rest of the
   frame uses them as usual.

No material has to be understood for this, and no object has to be found again in the next frame.

### What the shadow maps don't have

Some things cast no shadow in the game, like the big crystals, and others are too far away for it. Rays would go right
through them. These come from the draws of the picture. The game only draws them while they are on the screen, but they
stand still, so their triangles are captured once and kept. The camera of the picture has perspective, and what turns its
positions back into the world is one small compute pass.

A kept object is dropped when the game moves it, when it uses its memory for something else, or when you get to another
place.

### Leaves and hair

Their triangles are bigger than what is seen of them, and only their pixel shader knows where the holes are. But it has
just drawn the shadow map. When a ray hits such a triangle, the port looks up that spot in the map: if the map is further
away than the triangle, there was a hole, and the ray goes on.

### Simpler models

The shadow maps are drawn with simpler models than the picture, so a point on a rock can be inside of the rock that rays
see. A ray along the normal finds that out: when it hits the inner side of a model close by, the others start from there.

### Checked against the game

With a single ray to the middle of the sun, the shadow has to be the same as in the shadow map. In a frame of the forest
both agreed on 98.9 % of the pixels. The rest were mostly edges and places where the simpler models differ.

## Colors for what rays hit

A shadow only needs to know that something is there. A reflection needs its color, and the captured triangles don't have
one. Decoding the materials would be as much work as decoding the vertex shaders. But the game has already lit
everything that was on the screen, so the port remembers that:

1. In each frame, one of 64 pixels asks which triangle it shows, and stores its color with that triangle. The next frames
   refine it. It is kept relative to the brightness of the sun and the exposure of the camera, which the port reads from
   what the game gives its own lighting shader. So at night the water doesn't mirror a sunny cliff.
2. When a ray hits a triangle, that is what it sees. When nobody has seen this triangle yet, the average color of its
   mesh has to do.
3. A reflected ray looks at the picture first. When what it hits is on the screen, the reflection has all of its detail.

A mesh has the same indices in every frame, and that is how it is found again. The limits of this: something that never
was on the screen has no color, and then the game's own reflection stays. What was in the shade and is in the sun now
stays dark until it is seen again. And what the graphics card culls by itself, like ferns and grass, has no colors yet
when it is off the screen.

On a walk through the forest, where the exposure changes by a factor of ten between the sun and the shade, the remembered
colors were on average within 3 % of what then was on the screen.

**Bounced light** uses the same colors. The rays for ambient occlusion go six metres instead of one and a half, and bring
back the light of what they hit. That goes on top of the game's light probes, times the color of the surface.

## Removing the noise

A few rays per pixel give a noisy picture. The port adds up the results of up to 24 frames, following the motion of each
pixel, and then smooths what is left without crossing edges. The result was compared with a picture of 64 rays per pixel
and no filter: shadows have the same shape and softness, and only the finest detail is lost.

**DLSS Ray Reconstruction** would clean and upscale in one go, in place of DLSS Super Resolution. It pays off with
reflections and bounced light, which need more help than shadows. It asks for more than the port feeds DLSS today, but
the G-buffer has all of it: the diffuse and specular colors of the surface, normals, roughness, depth and motion. Two
things need work:

- It expects lighting that no other filter has touched, so the game's own temporal filters have to be off for the parts
  that rays replace.
- It is a file of its own, `nvngx_dlssd.dll`, under the same license as DLSS. It would be downloaded in the same way.

## Next steps

1. **Shadows of lamps.** Without the sun there are no shadow maps of it to take triangles from. They have to come from the
   draws of the picture instead.
2. **Path tracing.** All light comes from rays, and the game's lighting passes are skipped. It needs every lamp, which the
   game keeps in lists (`PointLightParameter`, `SpotLightParameter`) with position, color, range and cone.

## What it needs

A graphics card with `VK_KHR_ray_query` and `VK_EXT_transform_feedback`: NVIDIA RTX, AMD Radeon RX 6000 or newer, or Intel
Arc. The rays are the cheap part. Most of the time goes into capturing the triangles and building the structures anew,
which could be saved for everything that never moves.

# Ray tracing in this port

How rays light the demo, how that works without the game knowing about it, and what could come next.

It is off by default. *Ray tracing* in the Picture tab of the settings turns it on, and so does F9 in the game. There are
three steps, each on top of the one before:

| | What it does | What it needs |
|---|---|---|
| **Ray tracing** | Rays take over single effects of the game: shadows, ambient occlusion, reflections, bounced light | A graphics card with ray tracing |
| **Path tracing** | Rays follow the light all the way: from the sun, the sky and the lamps, off one thing onto the next | A very fast one |
| **DLSS Ray Reconstruction** | A neural network makes the finished picture of the noisy light, in place of the filter and DLSS | GeForce RTX, and one more file from NVIDIA |

Each kind of traced light has a level of its own, which is the number of rays for each pixel. Path tracing takes the
place of all four:

| Level | Off | Low | Medium | High | Ultra |
|---|---|---|---|---|---|
| Rays | The game's own | 1 | 2 | 4 | 8 |
| Path tracing | The settings above | 1 path, 1 bounce | 1 path, 2 bounces | 2 paths, 3 bounces | 4 paths, 4 bounces |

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
- **Lamps throw shadows.** In the game, the light of most lamps goes through walls and people.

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
| `LightClusterCS`, `LightPointLight`, `LightSpotLight` | Lamps, sorted into a grid. Few of them cast shadows | Shadows of all lamps | done |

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

A mesh has the same indices in every frame, and that is how it is found again. Ferns and grass are different, because the
graphics card chooses and places them itself, in another order each time. Their colors are kept by place instead, in a
table of small cells of the world.

Besides how a triangle was lit, the port keeps the color of its material and how much it glows. That is for what nobody
has seen lit yet: there, light is computed on the spot, from the sun with a shadow ray, one of the lamps, and what is known
of the light around. Something that never was on the screen gets the average color of what was.

On a walk through the forest, where the exposure changes by a factor of ten between the sun and the shade, the remembered
colors were on average within 3 % of what then was on the screen.

**Bounced light** uses the same colors. The rays for ambient occlusion go six metres instead of one and a half, and bring
back the light of what they hit. That goes on top of the game's light probes, times the color of the surface.

### Things that are only there for their shadow

Some triangles in the shadow map stand for nothing visible, like a wall far behind a window that keeps the sun out. A
reflected ray must not see them. Where the picture shows the sky, a ray from the camera finds out: whatever it hits there
is only a shadow's. It is marked, and from then on rays that look for light pass through.

## Path tracing

| The game's own | Path traced |
|---|---|
| ![The gate is dark and gray in the shade](images/paths-off.jpg) | ![Sunlight from the square brightens the gate](images/paths-on.jpg) |

With path tracing, a ray doesn't stop at what it hits. [`ray_tracing.comp`](../runtime/src/video_core/host_shaders/ray_tracing.comp)
does this for every path:

1. It starts at what the pixel shows, in a random direction that the surface favors.
2. At what it hits, light is computed: from the sun with a shadow ray, and from one lamp with a shadow ray, chosen by how
   much light it may bring. What glows adds its glow.
3. It goes on in a new random direction, tinted by the color of the surface, up to four times.
4. When it leaves the world, it finds the sky. That is the picture of the sky that the game has for its reflections.
5. At the end of the last bounce, what the port has learned of the game's own light there takes the place of all further
   ones.

What is seen directly keeps the materials of the game: skin, hair, cloth, wet stone. The port gives the game the light
around, the shadows and what is mirrored, and its shaders do the rest. So the look stays that of the game, and nothing had
to be written anew for each material. All reflections are traced, also the blurred ones of rough things, for which the
game only has a coarse picture of the surroundings.

**Rooms.** The demo lights its rooms brighter than the light through their windows could. Paths alone leave them nearly
black. That brightness is a part of how they were meant to look, so the share of the game's own light that no path
explains is added, darkened in the corners by rays.

## Removing the noise

### The filter of the port

A few rays per pixel give a noisy picture. The port adds up the results of up to 24 frames, following the motion of each
pixel, and then smooths what is left without crossing edges. The result was compared with a picture of 64 rays per pixel
and no filter: shadows have the same shape and softness, and only the finest detail is lost.

**Reflections** have a filter of their own with path tracing. The game brings one along, which limits every pixel to what
its neighbors show in the same frame. For a rough floor by a bright window that is wrong: of the few rays, hardly any finds
the window, all the neighbors are dark, and the highlight is thrown away again. Half of the light on such a floor was
lost, compared with 64 rays per pixel. The filter of the port goes by the roughness instead. Polished surfaces rely on the
newest frame, because what they show moves in its own way, and rough ones on many frames and on what is around. That floor
is now within 5 % of the one with 64 rays.

This works on any graphics card with ray tracing, and the upscaler of your choice comes after it.

### DLSS Ray Reconstruction

It cleans and upscales in one go, in place of the filter and of DLSS Super Resolution. The filter doesn't know what a
surface is made of, and has to choose between noise and blur. The network gets to know the material, and so it can tell a
sharp reflection from noise.

| The filter of the port | DLSS Ray Reconstruction |
|---|---|
| ![Blurred reflections on the wet ground](images/filter.jpg) | ![Sharp reflections on the wet ground](images/reconstruction.jpg) |

What the port does for it:

- **Light that no filter has touched.** Shadows, bounced light and the light of the lamps go into the picture as the rays
  brought them.
- **Reflections at full size**, as with path tracing. The game makes them at half the size, and blurs and enlarges them
  afterwards. The port traces them for every pixel and puts them in the place of the enlarged ones.
- **What the surfaces are like**: their diffuse and specular color, normal and roughness, from the images that the game
  has filled for its own lighting. Depth, motion and jitter are those that DLSS gets as well.
- **Linear light.** The game has already fitted the picture to a monitor when it gets to the upscaler, and that is where
  its effects expect it. The port takes the curve back before the network and applies it again behind it. White must not
  become too bright on the way: with a limit of 33 times the usual brightness, clouds got a tint and kept what had been in
  front of them. With about 3 they don't.

The filter still runs next to it, for one number: how much of the light in a room the paths don't explain. Taken from noisy
light, that would make everything too bright.

It is a file of its own, `nvngx_dlssd.dll`, under the same license as DLSS, and so not part of this project. The settings
offer to download it from NVIDIA.

## What it costs

Frames per second on a GeForce RTX 4090 and a Ryzen 7 7800X3D, in 1920x1080 at 67 % render scale, standing at the start of
each chapter:

| | Game's own light | Ray tracing, High | Path tracing, Medium | with Ray Reconstruction |
|---|---|---|---|---|
| Forest | 150 | 75 | 65 | 60 |
| Room | 220 | 105 | 105 | 95 |
| City | 75 | 70 | 70 | 70 |
| Citadel | 70 | 60 | 60 | 60 |

The numbers are rounded, and vary with what else the computer does. In the city and at the Citadel the processor is the
limit, so rays cost little there.

## Next steps

1. **Water.** Its waves have reflections and light of their own in the game, and only the reflections are traced.
2. **Structures that stay.** Capturing and building everything anew in each frame could be saved for what never moves.

## What it needs

A graphics card with `VK_KHR_ray_query` and `VK_EXT_transform_feedback`: NVIDIA RTX, AMD Radeon RX 6000 or newer, or Intel
Arc. It has been tried on a GeForce RTX 4090, and on the small Radeon in a Ryzen 7000, which draws the right picture but is
much too slow for rays. If a graphics card stops responding, the port says so and turns the rays off for the next start.
Without path tracing the rays are the cheap part, and most of the time goes into capturing the triangles and building the
structures.

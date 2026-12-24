# Quake II RTX Overdrive

[![Build Status](https://github.com/mstewart248/Q2RTX-MOD/actions/workflows/build.yml/badge.svg)](https://github.com/mstewart248/Q2RTX-MOD/actions/workflows/build.yml)

**Quake II RTX Overdrive** is a fork of NVIDIA's **Quake II RTX** that takes the
path tracer forward and pairs it with the content and the game logic of the 2023
*Quake II* remaster. It plays **Quake** too, with everything its 2021 remaster
ships (the original campaign, all five expansions and Threewave CTF), and
**Quake III Arena**, all path traced in the same engine.

Two things happened to the original project that this fork is built around.
NVIDIA's DLSS grew a denoiser (Ray Reconstruction), a frame generator and a
latency path, none of which Q2RTX ever shipped; and id/Nightdive released a
remaster whose maps, skeletal models, cinematics, navigation data and gameplay
Q2RTX cannot load at all. Overdrive does both: it is a modern DLSS integration,
and it plays the remaster's campaigns with real path-traced lighting instead of
the remaster's raster renderer. With your own copy of **Quake III Arena**, it
plays that too: [its campaign, arenas, weapons and bots](#quake-iii-arena-support),
path traced in the same engine. And with the **Quake** rerelease's paks, it
plays [all of that remaster's content](#quake-support): *Quake* and its
expansions *Scourge of Armagon*, *Dissolution of Eternity*, *Dimension of the
Past*, *Dimension of the Machine* and *Dawn of the Machine*, each running its
own QuakeC, plus the deathmatch and Threewave CTF maps in bot match.

Lineage: **Quake II RTX** builds on [Q2VKPT](http://brechpunkt.de/q2vkpt), which
builds on [Q2PRO](https://skuller.net/q2pro/), which is a modernised *Quake II*.
Most Q2PRO and Q2RTX console variables still work here.

## License

**Quake II RTX Overdrive** is licensed under the terms of the **GPL v.2** (GNU
General Public License). You can find the entire license in the
[license.txt](license.txt) file.

The **Quake II** game data files remain copyrighted and licensed under the
original id Software terms, so you cannot redistribute the pak files from the
original game — or from the remaster. The same goes for Quake III Arena's
`.pk3` files.

## Downloads

Get the newest package from
[Releases](https://github.com/mstewart248/Q2RTX-MOD/releases/latest) —
`Q2RTX-Overdrive-<version>-win64.zip`. It is a complete, playable build: both
executables, the game library, the compiled shaders and the stock Quake II RTX
media are all inside, so the only thing to add is **your own** `pak*.pak` files
from the original game, which cannot be redistributed. Extract the archive, drop
the paks into `baseq2/`, and read `README-FIRST.txt` in the archive root. For the
remaster content, see
[Playing the rerelease campaign](#playing-the-rerelease-campaign).

Every push is also built on the
[Actions](https://github.com/mstewart248/Q2RTX-MOD/actions) tab if you want the
very latest code rather than a release. Those artifacts are the binaries only —
`q2rtx_media.pkz` and `blue_noise.pkz` have to come from a release or from an
existing Quake II RTX install.

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/quake073.png)
![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/quake071.png)
![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/quake117.png)
![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/quake118.png)

---

# Features

* **Four renderers**, picked under **options** → **graphics settings** →
  **renderer...** or with `vid_rtx`:
  * **[Direct3D 12 path tracer](#direct3d-12-renderer)** (`vid_rtx 3`): the
    fastest, around 20% faster than Vulkan on the developer's RTX 5070 Ti. On
    Windows 10 it needs one DLL from Microsoft; see its section.
  * **Vulkan path tracer** (`vid_rtx 1`): the Quake II RTX renderer, carried
    forward, and the default.
  * **[Software renderer](#software-renderer)** (`vid_rtx 2`): id's original
    1997 renderer, rebuilt for today's CPUs: native 4K, multithreaded, 8-bit or
    32-bit colour.
  * **OpenGL** (`vid_rtx 0`): the Q2PRO rasteriser Quake II RTX shipped with,
    now with the remaster's MD5 models and its fog (`gl_fog`, shaders backend).
* **DLSS Super Resolution, Ray Reconstruction and Frame Generation (2–6×), and
  NVIDIA Reflex**, built straight against NGX with no Streamline. See
  [Upscaling, frame generation and latency](#upscaling-frame-generation-and-latency).
* **[DLSS 5 Neural Rendering](#dlss-5-neural-rendering)** on RTX 50 series
  cards: NVIDIA's neural model reworks the finished frame's detail, shadows,
  materials and tone, on both path tracers.
* **[Quake III Arena](#quake-iii-arena-support)** from your own `baseq3` paks,
  path traced: its campaign with the podium and medals, its arenas and CTF
  maps in bot match, its weapons, movement, player models and bots (Quake
  III's own bot AI), and its shaders, curved surfaces, skies and fog. With
  **[Team Arena](#team-arena)** too: its skirmish, its maps, its game
  types (One Flag CTF, Overload, Harvester) and its two demos in the attract
  loop.
* **[Quake](#quake-support)**, all of its 2021 remaster's content, from your
  own paks and path traced: the original campaign and all five expansions
  (*Scourge of Armagon*, *Dissolution of Eternity*, *Dimension of the Past*,
  *Dimension of the Machine* and *Dawn of the Machine*), each running its own
  `progs.dat` in a QuakeC virtual machine, with Quake's status bar, demos and
  saves; its deathmatch and Threewave CTF maps in bot match; its guns, and its Ranger as a player
  model; and its skies, sun, fog, teleporter gates you can see through, and
  [stained glass](#stained-glass) windows that throw their colours into the room.
* **[Doom 3](#doom-3-support)** and *Resurrection of Evil* from your own
  `pk4` files, path traced: Doom 3's own engine and game code run the
  campaign, with its menus, saves and loading screens, while every glowing
  panel, screen and sign lights the room, flickering and switching as the game
  drives its lights. Out on Mars, a [physical Mars sky](#mars-sky) replaces
  Doom 3's painted one, with each map's own weather and time of day.
* **A stronger [path tracer](#path-tracer)**: ReSTIR direct and global
  illumination, multi-bounce lighting from a radiance cache (SHaRC), full
  materials on bounces, parallax occlusion mapping, and an animated sky with a
  moving sun.
* **[Simulated fire and smoke](#simulated-fire-and-smoke-nvidia-flow)** with
  NVIDIA Flow: explosions, BFG plasma and rocket trails that light the room.
* **[Volumetric fog](#volumetric-fog-and-atmosphere)** lit by the sun, the sky
  and every light in the map, with real shadows through it, shaped by each
  remaster map's own fog.
* **[The Quake II (2023) remaster](#quake-ii-2023-rerelease-support)** read
  straight from its `pak0.pak`: every campaign including *Call of the Machine*,
  its skeletal models, HD cinematics, monsters and AI, weapon wheels and HUD.
  *Ground Zero* and *The Reckoning* play from the same game library. See
  [Playing the rerelease campaign](#playing-the-rerelease-campaign).
* **[Remaster demos](#demo-playback)** play alongside classic `.dm2` files.
* **[Bot match](#bot-match)**: deathmatch, team deathmatch or capture the flag
  against up to 15 bots, each with its own skill and its own pick of model and
  skin, on any deathmatch map, classic or remaster, or on the campaign's maps.
  [Co-op](#co-op-with-bots) plays the campaign with the bots on your side.
* **[Physical blood and gore](#gore-and-physical-blood)**: droplets are real,
  lit geometry that splats, runs down walls and pools.
* **[Sound](#sound)**: the remaster's room reverb, and Steam Audio with HRTF,
  occlusion, and ray-traced reflections and diffraction.
* **Post effects**: [motion blur](#motion-blur),
  [chromatic aberration](#chromatic-aberration), [film grain](#film-grain) and
  a [CRT filter](#crt-filter).
* **[Photo mode](#photo-mode)**: accumulated, noise-free screenshots with true
  depth of field, during play or demo playback.
* **[A CPU path tracer benchmark](#cpu-path-tracer-benchmark)** (`cpu_bench`).
* **Tools for modders**: [in-game light placement](#the-light-placement-system),
  an [expanded material system](#the-material-system) (with
  [stained glass](#stained-glass) lit from behind) and an
  [in-game material painter](#painting-material-maps-mat-author) that paints
  roughness, metallic, normal, emissive and height maps straight onto the 3D surfaces,
  [per-map settings](#per-map-settings-mapcvar), and
  [debugging commands](#authoring-and-debugging-tools).
* **[Everything Quake II RTX already had](#inherited-from-quake-ii-rtx)**.

Almost everything below is exposed in the in-game menu as well as on the
console. The renderer settings live under **Video** → **Advanced** and
**Effects**; the fog, blood and gameplay pages are their own submenus.

## Upscaling, frame generation and latency

| Feature | cvar | Notes |
|---|---|---|
| **DLSS Super Resolution** | `pt_dlss` | `-1` ultra-performance, `0` off, `1` performance, `2` balanced, `3` quality, `4` ultra-quality, `5` DLAA. Built against the current NVIDIA DLSS SDK — no patched SDK needed. |
| **DLSS Ray Reconstruction** | `pt_dlss_dldn` | DLSS's own denoiser *and* upscaler in one pass. By default it **replaces** A-SVGF (`pt_dlss_bypass_denoiser 1`), which is what the RR integration guide asks for: RR wants the raw, independent path-traced samples that A-SVGF's temporal accumulation destroys. Turning RR on also switches TAA and the classic denoiser off, and restores your previous settings when you turn it back off. |
| **DLSS model** | `pt_dlss_model`, `pt_dlss_rr_model` | Which generation of the model runs, to compare them. Only the row for the feature in use is shown. `0` (default) is the newest in both. Super Resolution (`pt_dlss_model`): `5` / `6` CNN (presets E, F), `10` / `11` transformer 1 (J, K), `12` / `13` transformer 2 (L, M), `-1` NVIDIA's choice for the quality mode. Ray Reconstruction (`pt_dlss_rr_model`): `4` / `5` transformer 1 (D, E), `6` transformer 2 (F); NVIDIA has removed its CNN models from the DLL. Older is not always faster: measured on a 5070 Ti at 4K output, Super Resolution at performance costs 0.8 ms (CNN), 1.5 ms (transformer 1) or 2.1 ms (preset M), and Ray Reconstruction 3.4 ms (transformer 1) or 3.7 ms (transformer 2), but with DLAA transformer 1 is the *slower* RR model (13.7 against 11.4 ms). |
| **DLSS Frame Generation** | `pt_dlss_fg` | `0` off, or a multiplier of `2`–`6`. Implemented directly against NGX (`nvsdk_ngx_helpers_dlssg_vk.h`) — **no Streamline dependency**. Pick the multiplier so *base framerate × multiplier ≈ your refresh rate*, so a heavier scene wants a **higher** multiplier, not a lower one. Check the base rate with `pt_dlss_fg_stats 1`. |
| **DLSS 5 Neural Rendering** | `pt_dlss5` | RTX 50 series. Runs on the finished frame; see [DLSS 5 Neural Rendering](#dlss-5-neural-rendering) below. |
| **NVIDIA Reflex** | `pt_reflex` | `0` off, `1` on, `2` on + boost. Implemented over `VK_NV_low_latency2`, so it needs **no SDK at all**. Measured here at 16 ms → 3 ms without frame generation. `pt_reflex_fps_max` is a Reflex-paced frame cap, which is smoother and lower latency than sleeping in the main loop; `pt_dlss_fg_pace_to_refresh 1` caps the *render* rate to refresh ÷ multiplier so the presented rate lands exactly on the display refresh. |

The DLSS runtime DLLs are not in the package: put NVIDIA's `nvngx_dlss.dll`,
`nvngx_dlssd.dll` and `nvngx_dlssg.dll` beside `q2rtx.exe` (see
`README-FIRST.txt`). The menu offers each DLSS control only when its DLL is
there on an NVIDIA GPU that can run it (frame generation wants an RTX 40 or
later, which NGX reports once DLSS is on), DLSS 5 only with
`nvngx_dlssnr.dll`, and Reflex only on NVIDIA. A setting left on in a config
for one that is missing counts as off. The read-only `pt_dlss_available`,
`pt_dlss_dldn_available`, `pt_dlss_fg_available`, `pt_dlss5_available` and
`pt_reflex_available` say what was found.

**Use current DLLs: 310.9.16 or newer.** Ray Reconstruction here is given
inputs that older DLSS releases most likely do not handle: the responsivity
mask (`pt_dlss_animated_responsive`), for screens and animated textures that
have no motion vectors, and the transparency layer (`pt_dlss_particle_layer`),
which stops particles from ghosting. With an older `nvngx_dlssd.dll`, such as
one taken from another game's folder, RR has crashed the game as soon as it was
switched on, or drawn nothing but the particles, while Super Resolution and
frame generation kept working
([#50](https://github.com/mstewart248/Q2RTX-MOD/issues/50)). The DLLs from a
current [Streamline SDK release](https://github.com/NVIDIA-RTX/Streamline/releases)
work (2.14.16, whose DLLs are 310.9.16.0). The game does not use Streamline; it
only needs the three DLLs. A DLL's version is under **Properties** →
**Details** in Explorer.

DLSS-specific renderer work that made the above actually look right:

* **Full-resolution reflection and refraction fields** (`pt_dlss_split_fields`,
  default on with DLSS). Q2RTX checkerboards glass and water between a
  reflection and a refraction field. The DLSS-RR integration guide explicitly
  lists checkerboarding as a practice to avoid, and it also feeds DLSS-SR
  inconsistent motion vectors. Costs a second lighting pass over the frame.
* **Guide-buffer selection for split surfaces** (`pt_dlss_guide_field`, and the
  per-material `dlss_guide_field` override). On a glass or water pixel the
  renderer has two layers and DLSS-RR can only be told about one: `0`
  refraction, `1` whichever is brighter, `2` reflection, `3` reflection on glass
  only while water and slime keep the refraction.
* **Mirror guides for chrome models** (`pt_dlss_mirror_guides`) — the viewer
  weapon hands RR the mirror's own normal/albedo/roughness instead of the
  reflected surface's.
* **Reflection/refraction motion vectors** with a bounce guard
  (`pt_dlss_mv_bounce_guard`) so multi-bounce paths stop writing `Inf` into the
  motion buffer.
* **Diffuse and specular hit-distance guides** (`pt_dlss_diff_hitdist`,
  `pt_dlss_spec_hitdist`) — RR was previously sizing its diffuse spatial filter
  with no signal at all.
* **Bloom and tone mapping** reworked for the DLSS output chain.
* **Frame generation from a standstill** (`pt_dlss_fg_proj`, on by default).
  Starting to walk forward used to make parts of the screen hold and then snap
  into place. DLSS-G rebuilds each pixel's position from the depth buffer, and
  the projection it was handed did not match the 1/z depth Q2RTX writes, so
  forward movement was reprojected 20–100× too far. Turning was never affected.
* **Non-NVIDIA GPUs** start cleanly with DLSS and frame generation switched
  off, rather than trying to initialise NGX on hardware that cannot run it.
* An extensive DLSS/G-buffer debug view set: `pt_dlss_debug`,
  `pt_dlss_fg_stats`, `pt_dlss_fg_indicator`, `pt_dlss_fg_compare`.

### DLSS 5 Neural Rendering

NVIDIA's DLSS 5 neural rendering model (`nvngx_dlssnr.dll`, RTX 50 series)
runs on the finished frame: after bloom and tone mapping, before frame
generation and the HUD, on both the Vulkan and the Direct3D 12 path tracer. It
reworks the picture's detail, shadows and materials, and its lightness, darkness
and colour. It needs DLSS on (any `pt_dlss` mode) and a driver that supports
it.

The model is not in the package: put `nvngx_dlssnr.dll` (310.9.16 or newer)
beside `q2rtx.exe` and the option appears under **Video** →
**reconstruction...** → **DLSS 5 Neural Rendering**. If it does not start,
`dlss5_info` in the console says why, and also shows how much VRAM the model
holds.

The model's own controls follow RTX Remix's DLSS 5 panel, with the same names
and defaults. All of them apply live except the network, which rebuilds the
model after a short pause.

| cvar | Default | Notes |
|---|---|---|
| `pt_dlss5` | `0` | On/off. |
| `pt_dlss5_preset` | `2` | The network: `2` the lightweight FP8 network (the fast one, and the one RTX Remix uses), `1` the full network, `0` the DLL's default. |
| `pt_dlss5_style` | `0` | Model A, B or C (`0`–`2`). How each one looks depends on the scene, so compare them. |
| `pt_dlss5_intensity` | `1` | The whole effect at once. |
| `pt_dlss5_local_structure` | `0.7` | Structure intensity: details, shadows and materials. Lower keeps the original structure. |
| `pt_dlss5_local_tone` | `0.3` | Tone intensity: lightness, darkness and colour. Lower keeps the original tone. |
| `pt_dlss5_automask` | `1` | The model's own character mask. |
| `pt_dlss5_skin` | `0.5` | Character intensity: structure changes on the characters the auto mask finds. Not used while the auto mask is off. |
| `pt_dlss5_ui_correction` | `0` | The model's UI correction. The frame it sees has no HUD, so off is expected. |

Then three of this port's own, applied after the model and also live:

| cvar | Default | Notes |
|---|---|---|
| `pt_dlss5_strength` | `1` | How much of the model's change reaches the screen: `0` is the original frame, above `1` exaggerates it. |
| `pt_dlss5_colour` | `0` | `0` keeps the original colours and takes only the model's lighting change; `1` takes its colours too. On Quake II the model tends to re-grade colour from one moment to the next, which is why `0` is the default. |
| `pt_dlss5_compare` | `0` | `1` split screen (the left half is the frame without DLSS 5), `2` only what the model changed, ×8. |

The model works on SDR images. Under HDR output (`vid_hdr`) it is shown the
frame SDR mode would have produced, and its change is mapped back onto the HDR
image, so highlights keep their range. On Vulkan, `pt_dlss5_drugs 1` pauses the
game and feeds the model its own output, frame after frame.

## Quake III Arena support

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/Q3.png)

Quake III Arena's maps, models, weapons, bots and single-player campaign run
inside the Quake II engine, path traced like everything else. Nothing from
Quake III ships with this project: copy your own retail `pak0.pk3` through
`pak8.pk3` into a `baseq3` folder next to the exe. The game finds them at
start-up (`fs_quake3` turns on and the console prints *Quake III Arena data:
N pk3 file(s)*), and the Quake III options below appear in the menus. Without
them, none of them show.

### Single player

**Single player** → **quake iii arena** opens Quake III's own campaign, in its
own menus: *choose level* by tier with each arena's levelshot, the difficulty
(*I Can Win* to *Nightmare!*), the bots of each arena with their Quake III
names, characters and skills, the intro and tier videos, the end-of-match
podium with medals and the announcer, and the records it keeps. Each arena is
played as deathmatch with Quake III's rules. `levelshots` makes the levelshot
pictures for the menus from your own maps.

### Team Arena

With Team Arena's `pak0.pk3` as well, in `baseq3/missionpack` (`fs_quake3_ta`
turns on and the console prints *Quake III Team Arena data: 1 pk3 file(s)*),
**quake iii arena** asks which: **single player**, the campaign above, or
**team arena**, Team Arena's skirmish on a page laid out like its own, with
its art and music. Pick the game type (free for all, tournament, team
deathmatch, capture the flag, one flag CTF, overload or harvester), a map
from the strip of levelshots, your team and the other one from its five
(Crusaders, Intruders, Pagans, Stroggs, The Fallen), and the skill. Your
team's members play beside you on red and the other team's on blue, each as
its Team Arena character; a tournament puts you against the map's champion.
A match ends at 10 frags or 5 captures (4 obelisks in Overload, 15 skulls in
Harvester) and returns to the page.

Its 20 maps play with its own game types and rules: **One Flag CTF** (the
white flag from the middle into their base), **Overload** (bring down their
obelisk), **Harvester** (the skulls from the middle obelisk, carried to
theirs), the Kamikaze and Invulnerability holdables, the persistent powerups
(Scout, Guard, Doubler, Ammo Regen) and the nailgun, prox launcher and
chaingun. The bots play its games: they carry the white flag, shoot at the
obelisk, pick up skulls and bring them in, and some stay back to defend. On
the bot match and start server pages, the **quake iii arena** map set lists
Team Arena's maps after Quake III's.

Its three big outdoor maps (*Overdose*, *Distant Screams*, *Final Strike*,
`mpterra1`-`3`) reach past ±4096 units, where Quake II's 16-bit positions
wrap around: players were thrown across the map, out of bounds or into
walls. A map that goes past ±4096 sends its positions as 32-bit instead
(`sv_wide_coords`: 1 such maps, the default; 2 every map; 0 never), and so
do demos recorded on one. Maps inside ±4096 keep the stream they had.

On its maps the HUD is Team Arena's own, laid out as its `hud.menu` drew it
in its own fonts: the bar along the bottom with the flag and items you
carry, ammo, health with your head, armor and the scores, each panel in your
team's colour with its scanlines, flashing when your health is low, when you
carry a flag and over a team's score while the other has its flag; the
powerup timers at the right. In a team game the teammate picked out at the
lower left shows their head, name, where they are, health, armor, gun, job
and powerup (`nextteammember` / `prevteammember` pick another), and where you
are shows at the lower right. `cl_q3_hud_ta`: 1 on Team Arena's maps (the
default), 0 Quake III's HUD there too, 2 on every map Quake III's would draw.

The bots talk as Team Arena's did: in CTF they tell you whether they would
rather attack or defend, and call out when they take a flag, when the enemy
has yours and when the base is under attack. You hear them in their
character's voice, their head shows at the top left for a moment and what
they said is printed. `vsay <line>`, `vsay_team <line>`, `vtell <client
number> <line>` (and `vosay`, `vosay_team`, `votell`: heard, not printed)
and `vtaunt` send your own, the line one of the voice files' names
(`vsay_team getflag`).

Team Arena's own two demos, the CTF matches its menu played (`MPDEMO1` on
*Base Siege*, `MPDEMO2` on *Inner Sanctums*), join the
[attract loop](#demo-playback) at the main menu, and `q3demo
missionpack/demos/MPDEMO1.dm_48` plays one by hand. They are Quake III's
own recordings (protocol 48, the 1.27 network stream), played back by the
game on their maps: you watch through Willits's eyes, with the gun in hand,
Team Arena's HUD and its teammate panel, the players in their Team Arena
uniforms, the shots, rockets, nails, rails and mines as Quake III's guns draw
them in a bot match, the items, doors, jump pads and flags, the flag and
capture announcements, the obituaries and the voice chat.

Its terrain blends one rock into the next by the map's vertex alpha
(`alphaGen vertex`), as it did, rather than drawing the second rock's
triangles whole over the grass. Its trees' branches, white twigs on black
that only darken what is behind them, are cut out as dark twigs against the
sky. `pt_q3_cloud_shadow 1` makes the red clouds in the outdoor maps' sky
cast real shadows: where they pass in front of the sun its light, and the
sky's, dims on everything outside, not only the terrain, and the terrain's
painted-on cloud layer is left out. The shadows are the sky's own clouds,
moving as they do: open blue sky casts none, and the orange clouds the
darkest. `pt_q3_cloud_shadow_strength` (0.6, at most 0.9) is how much of the
light the thickest cloud takes, `pt_q3_cloud_shadow_sky` (1) how much the
clouds take of the sky's light as well as the sun's (0 = the sun's only),
`pt_q3_cloud_shadow_height` (2048) how big the shadows are and how fast they
cross, and `pt_q3_cloud_shadow_soft` (2) how soft their edges are. The
switch is **Quake III cloud shadows** on the environment setup page, shown
when the Quake III paks are installed; it is off by default. It works on
every Quake III and Team Arena level whose sky has a sun and cloud layers,
and does nothing under a black, star, nebula or space sky.

### Bot match

With the paks installed, the bot match page gets a **map set** row:
**quake iii arena** offers its deathmatch and tourney arenas, *Introduction*
through *The Very End Of You* plus the four *pro* maps, and in capture the
flag its CTF maps, *Dueling Keeps* through *Across Space*. Its jump pads,
teleporters, movers, speakers and music work. Its items map onto Quake II's
one for one, drawn with Quake III's own models, and Haste, Regeneration,
Flight and the two holdables (the medkit and the personal teleporter) work as
they did in Quake III. More rows set how it plays, and they work on Quake II
maps too:

* **Health and armor** (`g_q3_items`): Quake III's amounts (5 / 25 / 50 / 100
  health, 5 / 50 / 100 armor) and its *Battle Suit*, or Quake II's own and the
  *Environment Suit*.
* **Weapons** (`g_q3_weapons`): Quake II's guns, Quake III's (gauntlet,
  machinegun, shotgun, grenade and rocket launchers, lightning gun, railgun,
  plasma gun and BFG10K), or **by player model**, so a Quake III model gets
  Quake III's guns and a Quake II model Quake II's. **Spawn with** (`g_q3_kit`)
  says what Quake II's guns start from. With Quake installed, **quake**
  (`g_q3_weapons 3`, and it needs no Quake III) deals Quake's guns instead:
  the axe, shotgun and super shotgun, nailgun and super nailgun, grenade and
  rocket launchers and the Thunderbolt, with Quake's damage, ammo, pickups and
  obituaries. Everyone spawns with the axe and shotgun, nails come out of
  bullets, and both launchers fire rockets. They are drawn with Quake's own
  models, and with its icons in the weapon bar and wheel; their explosions
  and rocket trails are the [simulated fire and smoke](#simulated-fire-and-smoke-nvidia-flow).
* **Movement** (`g_q3_physics`): Quake II's running, jumping and knockback, or
  Quake III's: its speed, friction, jump height and knockback, so strafe
  jumping and rocket jumps work the way they did there.
* **Friendly fire** (`bot_friendly_fire`): off by default, as in Quake III.
* **Bot models** (`bot_models`): Quake II's, Quake III's bots (Sarge, Doom,
  Major, Klesk and the rest, each with its own name), or both.
* **Bot AI** (`bot_q3_ai`): **quake ii**, the bots described under [Bot match](#bot-match);
  **quake iii characters**, the same brain driven by each Quake III bot's
  character file (its aim, reaction, accuracy and weapon preferences); or
  **quake iii engine**, the whole of Quake III's bot engine (the open-source
  botlib, its area-awareness navigation and its game AI): Quake III's
  movement, item timing, chat and team play, on any Quake III map with its
  `.aas` file. Other maps fall back to the characters.
* **Team leader** (`bot_q3_human_leader`): in team games, Quake III's bots
  pick their own leader and give each other orders (*get the flag*, *defend
  the base*). Say *I am the leader* in team chat to take over, and *I quit
  being the leader* to hand it back. **You** makes you the leader from the
  start, as Quake III did.

### Multiplayer

**Multiplayer** → **start server** has the same rows: the map set and the
Quake III arenas and CTF maps, the game mode, health and armor, weapons,
movement and friendly fire, plus **bots** (`bot_server_count`, none by
default) to fill empty slots with the bot match's line-up. The server sends
its weapons and movement rules to every player, so each one's guns and
movement prediction match it, and everyone sees each other's Quake III
models. Each player needs their own Quake III paks to join a Quake III map:
the server never sends Quake III's files, and tells a player without them
what is missing.

### Weapons

Quake III's guns are drawn in your hand on their own tags, with their own
firing, raising and lowering animations, muzzle flashes and sounds. Shells fly
from the machinegun and shotgun (`cl_brass_time`), shots leave burn marks and
bullet holes (`cl_q3_marks_time`), and rockets, plasma and the BFG use the
[NVIDIA Flow](#simulated-fire-and-smoke-nvidia-flow) fire and smoke. They are
on the [weapon wheel](#quake-ii-2023-rerelease-support) with their own icons.
With `cl_classic_railgun 0`, the Q2RTX railgun stands in for Quake III's, in
your hand and on the ground; `1` shows Quake III's.

### Player models

**Player setup** shows every installed model in a grid with a live preview,
Quake III's models and skins included (`cl_q3_players`). A Quake III model
animates with its own legs, torso and head, and in team games wears its red or
blue skin.

### Rendering

* **Shaders**: Quake III's shader stages (blending, scrolling, rotating,
  turbulent and animated textures, environment maps) run in the path tracer,
  and `deformVertexes` moves the geometry (`pt_q3_deform`). Glowing stages
  become real lights. The shader code is only built into the path tracer while
  Quake III content is in view (`pt_q3_shaders 1`, the default), so Quake II
  maps don't pay for it.
* **Curved surfaces**: Quake III's patches are tessellated and collide like
  any other wall.
* **Skies**: each map's sky with its cloud layers moving
  (`pt_q3_sky_clouds`), and its `q3map_sun` as the path tracer's sun
  (`pt_q3_sun_scale`, `pt_q3_sun_color`). `sky_override` swaps in another sky.
* **Fog**: fog brushes become [volumetric fog](#volumetric-fog-and-atmosphere)
  (`pt_fog_q3_thickness`).
* **Mirrors and portals** reflect and look through, as in Quake III, and so
  do Quake's teleporter gates. Light comes through a portal too, so a lit room
  on the far side lights this one, and a lamp behind a teleporter gate shines
  through it (`pt_portal_light`), and DLSS Ray
  Reconstruction is told to trust the current frame on a portal's view, which
  moves under the flat surface's motion vectors (`pt_dlss_portal_responsive`).
* **Materials**: `baseq3/materials/quake3.mat` gives Quake III's textures
  roughness, metal and normal maps. Quake III's painted-on environment-map
  shine becomes a real reflection of the room (`pt_q3_env_shine 1`, the
  default; `0` draws it as Quake III did). The health orbs are glass, and
  throw caustics on the floor around them.

### Modding

Quake III maps use the same tools as Quake II's, from `baseq3`:

* `baseq3/materials/quake3.mat`, plus a `<map>.mat` per map, and the source
  images in `baseq3/materialDev`. A `stage<N>_` key (`stage1_map`,
  `stage2_roughness_override`, `stage1_emissive_factor`) sets one stage of a
  Quake III shader, from the file or from the `mat` console command.
* `baseq3/maps/<map>.cfg` for [per-map settings](#per-map-settings-mapcvar),
  and `baseq3/maps/lights/<map>.cfg` for
  [placed lights](#the-light-placement-system).

## Quake support

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/Q1.jpg)

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/Q1_pic.jpg)

Quake's campaigns and maps run inside the Quake II engine, path traced like
everything else. Nothing from Quake ships with this project. Copy the episode
folders from your own install of the Quake rerelease into a folder named `id1`
next to the exe: `id1`, and any of `hipnotic`, `rogue`, `dopa`, `mg1`, `mg3`
and `ctf`, each with its `pak0.pak` (so the first is `id1/id1/pak0.pak`). The
game finds them at start-up (`fs_quake1` counts the episodes and the console
prints *Quake 1 data: N episode(s)*), and the Quake options below appear in the
menus. Without them, none of them show, and the project's own `id1` files stay
out of Quake II's way.

Quake's maps are renamed so they never collide with Quake II's: `q1/<map>` for
the original game (`map q1/e1m1`) and `q1/<episode>/<map>` for an add-on
(`map q1/mg1/hub`).

### Single player

**Single player** → **quake** lists the campaigns you have: *Quake*, *Scourge
of Armagon*, *Dissolution of Eternity*, *Dimension of the Past*, *Dimension of
the Machine* and *Dawn of the Machine*. Each starts on its own start map on
Normal, and the start map's skill halls pick the difficulty for the rest, as in
Quake.

Each campaign runs **its own `progs.dat`** in a QuakeC virtual machine
(`g_q1_progs 1`, the default), so its monsters, weapons, items, doors, lifts,
secrets, intermissions and end text are Quake's own code rather than a copy of
it. The add-ons' new monsters, weapons and entities come with them, and so does
*Dimension of the Machine*'s fog, which changes room by room. So do *Scourge of
Armagon*'s low-gravity rooms (`trigger_setgravity`, as on its start map and
`hip1m4`), with the player's own gravity sent to the client so prediction falls
the same way, and *Ziggurat Vertigo*'s low gravity for the whole level. The status bar is
Quake's own, drawn from its own graphics; **Tab** shows Quake's scoreboard; and
saving and loading work. Quake has no crouch, so the crouch key does nothing.

Quake's demos join the [attract loop](#demo-playback) at the main menu, and
`q1demo id1/id1/demo1.dem` plays one by hand.

### Bot match and multiplayer

With Quake's paks, **map set** on the bot match and **start server** pages
offers **quake**: its eight deathmatch maps, the add-ons' arenas and every level
of the first game, and in capture the flag the Threewave CTF maps. Their items,
doors, lifts, buttons, teleporters and exploding boxes become Quake II's, and
their monsters are left out.

**Weapons** → **quake** (`g_q3_weapons 3`, and it needs no Quake III) deals
Quake's guns, on Quake II maps too: the axe, the shotgun and super shotgun, the
nailgun and super nailgun, the grenade and rocket launchers and the
Thunderbolt, with Quake's damage, ammo, pickups and obituaries. **Player setup**
lists Quake's Ranger first (`quake1/ranger`), with Quake's own animations and
sounds; under **weapons** → **by player model**, the Ranger plays with Quake's
guns while everyone else keeps their own.

### Rendering

* **Lights**: Quake's lamps, torches and glowing textures light the room, and
  flicker and switch with the map's light styles. The light entities Quake's
  compiler baked into the map are [map lights](#standing-in-for-the-maps-own-lights),
  ready to be stood in for with `light replace`.
* **Skies**: each map's two-layer scrolling sky, or its skybox, in Quake's own
  colours, under **sky type** → **overdrive**. On a Quake map the environment
  menu sets how bright it looks (`pt_q1_sky_brightness`), the light it casts and
  its colour (`pt_q1_sky_light`, `_r`, `_g`, `_b`), and how much it lights the
  fog (`pt_q1_sky_fog`). A foggy map's sky is tinted toward the fog's colour as
  much as the map's `_skyfog` asks, as the rerelease draws it: *The House of
  Chthon*'s purple (`pt_q1_skyfog`, 0 = the sky's own colours).
* **Sun**: the maps that ask for one with `_sunlight` (*Dimension of the Past*,
  *Dimension of the Machine*, *Dawn of the Machine*) get the path tracer's sun,
  from the direction in their `_sun_mangle` (`pt_q1_sun`, `pt_q1_sun_scale`).
* **Fog**: a map's own `fog` becomes [volumetric fog](#volumetric-fog-and-atmosphere).
* **Teleporters**: a slipgate shows the place it leads to, with a ripple
  (`pt_q1_teleport_portals`, `pt_q1_teleport_warp`), and the light on the far
  side comes through it (`pt_portal_light`). A gate whose view would start under
  the far floor is raised to `pt_q1_teleport_clearance` (8) units above it.
* **Materials**: `id1/materials/quake1.mat` gives Quake's textures normal,
  roughness, metal and emissive maps, shaded the way Quake II RTX shades its
  own. Its windows are [stained glass](#stained-glass): the light behind them
  comes into the room, and into the fog, in the glass's colours.
* **Fire and blood**: rockets, grenades, lava balls and exploding boxes use the
  [simulated fire and smoke](#simulated-fire-and-smoke-nvidia-flow), and gibs
  leave three times Quake II's blood trail (`cl_q1_gib_drops`, on the blood
  menu as **quake gib trail**).

### Modding

Quake maps use the same tools as Quake II's, from `id1`:

* `id1/materials/quake1.mat`, plus `id1/maps/q1/<map>.mat` per map, and the
  source images in `id1/materialDev`.
* `id1/maps/quake1.cfg` for every Quake map, then `id1/maps/q1/<map>.cfg`
  (`id1/maps/q1/<episode>/<map>.cfg` for an add-on's) for
  [per-map settings](#per-map-settings-mapcvar), and
  `id1/maps/lights/q1/<map>.cfg` for [placed lights](#the-light-placement-system).

## Doom 3 support

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/Doom3.jpg)

Doom 3's single-player campaign and its expansion, *Resurrection of Evil*, run
inside the Quake II engine, path traced like everything else. Nothing from
Doom 3 ships with this project. Copy the game folders from your own copy of
the **original** Doom 3 (Steam's *DOOM 3*, or a CD or GOG copy patched to
1.3.1) next to the exe:

* `base/pak000.pk4` to `base/pak008.pk4` for Doom 3
* `d3xp/pak000.pk4` for *Resurrection of Evil*, if you have it

On Steam these are the `base` and `d3xp` folders in `steamapps/common/DOOM 3`;
copying the two whole folders is fine. The *BFG Edition*'s data is different
and does not load. Play from the rerelease game directory, where Doom 3's
materials, map settings and lights live (with the rerelease installed, Q2RTX
starts there), and **Single player** offers **doom 3** and **doom 3:
resurrection of evil**.
Without the paks, neither shows.

### How it runs

Doom 3's own engine and game code run it: [dhewm3](https://github.com/dhewm/dhewm3)
1.5.5, built into three DLLs in `d3engine/` (`d3engine.dll`, `base.dll` and
`d3xp.dll`) that ship with the release and are kept apart from the rest of the
project under the GPL (see `licenses/doom3`). So the monsters, scripts,
cutscenes, PDAs, doors, lifts and objectives are Doom 3's own, and so are its
main menu (*New Game*, *Load Game*, *Save Game*), its loading screens, its HUD
and its sound. Each frame the game hands over its view, entities, effects and
screens, and the path tracer draws them. Doom 3 keeps its own settings and
savegames in `d3save/`. From the console, `map d3/<map>` (`map d3/mc_underground`)
or `map d3xp/<map>` starts a map.

### Rendering

* **The glows are the lights.** Doom 3 lit its rooms with projected lights.
  Here every glowing surface (a light panel, a screen, a sign, a fire) lights
  the room the path tracer's way, and follows the game's lights as they are
  now: lamps flicker, switch off, fade and change colour as Doom 3's scripts
  drive them.
* **Screens.** The computer screens and displays are drawn live, with the
  glass over them reflecting the room.
* **Glass** reflects through Doom 3's own print and smudge masks
  (`pt_glass_coat`), and mirrors are true reflections.
* **Decals.** Stains, dirt, scorch marks and blood darken the surface they lie
  on, as in Doom 3, rather than floating over it.
* **Fire and smoke.** Explosions, the fire jets in *mc_underground*, vent steam
  and other smoke can be [NVIDIA Flow](#simulated-fire-and-smoke-nvidia-flow)
  simulations in place of Doom 3's particles, and fire lights the room.
* **Both path tracers** draw it: [Direct3D 12](#direct3d-12-renderer) and
  Vulkan.

**Effects** → **doom 3 effects** (shown only with the paks installed) has the
Doom 3 options: Flow or Doom 3's own particles for each effect, how bright the
muzzle flash and plasma lights are, what dead monsters do (Doom 3's burn-away
or a melt into blood, and how long they lie first), whether bodies and spent
casings stay, wounds on bodies, and the screens' brightness and reflection.
The defaults are Doom 3's own.

### Mars sky

Doom 3 painted its sky over Mars onto a cube, and it can look flat. On the
Mars maps a physical Martian sky takes its place. It is the same kind of sky as
Quake II RTX's Earth and Stroggos: it lights the level, the sun's light and
shadows come from it, and it changes with the time of day.

* **Thin CO2 and dust.** The dust colours the sky and the horizon; round the
  sun, and at sunset, it scatters blue, as it does on Mars.
* **The sun as seen from Mars.** Its light is 43% of Earth's, and its shadows
  are cast by a sun 0.35° across, about two thirds of its size from Earth, so
  they are sharper.
* **Seven kinds of weather** (`sky_mars_dust`): `0` clear (a dust optical depth
  of 0.3), `1` typical (0.6, the default), `2` dusty (1.5), `3` a dust storm
  (4), where the sun is only a glow and the light comes from the whole sky, `4`
  a dark storm, whose dust soaks up the light, so the sky is much darker and
  brightest on the sun's side, `5` a blue sunset, a dim sky with the sun's disc
  in a blue glow as it nears the horizon, and `6` a shaded storm, a dust storm
  that falls off away from the sun. The last three are invented.
* **Each map's own weather and hour**, set in `rerelease/maps/d3/<map>.cfg`
  with `sky_map_mars_dust`, `sky_map_sun_elevation` and `sky_map_sun_azimuth`,
  and `sky_map_sun_animate_scale` for how fast its day passes
  (see [per-map settings](#per-map-settings-mapcvar)). The first day runs from
  a storm at dawn over Mars City to a clear sunset over Recycling, and the
  monorail leaves the next morning under a clear sky. A map sets its weather as
  it loads; the **mars dust** row under **Options** → **environment setup**
  changes it until the next map.

The same two views at each dust level, rendered in photo mode:

| Weather | | |
|---|---|---|
| **clear** (`0`) | ![Mars sky, clear](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/MarsClear.jpg) | ![Mars sky, clear](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/MarsClear2.jpg) |
| **typical** (`1`) | ![Mars sky, typical](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/MarsTypical.jpg) | ![Mars sky, typical](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/MarsTypical2.jpg) |
| **dusty** (`2`) | ![Mars sky, dusty](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/MarsDusty.jpg) | ![Mars sky, dusty](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/MarsDusty2.jpg) |
| **dust storm** (`3`) | ![Mars sky, dust storm](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/MarsStorm.jpg) | ![Mars sky, dust storm](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/MarsStorm2.jpg) |

Doom 3's sky material decides which maps are on Mars: Mars City's
`commoutside` and the `desert` sky. Hell keeps its own sky, and so does Phobos
in *Resurrection of Evil*, which has no air to light. **Effects** → **doom 3
effects** → **mars sky** (`d3_mars_sky`) switches back to Doom 3's painted sky.
All this holds in the **overdrive** sky type, where each map picks its own sky.
**mars** under **Options** → **environment setup** → **sky type** (`sky_type 4`,
or `use_procedural_sky mars` in a map's cfg) puts the Martian sky over any map,
Quake II's included.

The sky's tables, one set per dust level in `baseq2/env/*_mars_*.dds`, are
precomputed by `tools/skygen`. It is a rebuild of Bruneton's precomputed
atmospheric scattering, and from Earth's settings it gives back the Earth
tables Quake II RTX ships with, to within about 2%. The Mars data (CO2, and Mie
theory for Martian dust) is from
[CosmoScout VR](https://github.com/cosmoscout/cosmoscout-vr)'s CC0 tables, and
`tools/skygen/mars.cfg` holds the settings.

### Modding

Doom 3 maps use the same tools as Quake II's, from `rerelease`:

* `rerelease/materials/doom3.mat`, plus a `<map>.mat` per map, and the source
  images in `rerelease/materialDev/doom3`. The [`mat` command](#the-mat-command)
  and the [material painter](#painting-material-maps-mat-author) work on
  Doom 3's surfaces, and `mat decal` on the decal under the crosshair.
* `rerelease/maps/d3/<map>.cfg` for [per-map settings](#per-map-settings-mapcvar),
  and `rerelease/maps/lights/d3/<map>.cfg` for
  [placed lights](#the-light-placement-system).

## Path tracer

* **ReSTIR direct illumination** (`pt_restir`, menu: *ReStir Direct
  Illumination*) with temporal reuse, permutation sampling, spatial reuse
  (`pt_restir_spatial`), pairwise MIS (`pt_restir_pairwise`), a boiling filter
  (`pt_restir_boiling`), a tunable history length (`pt_restir_m_clamp`) and its
  own debug views (`pt_restir_debug`). Its brightness bias has been measured
  against plain RIS and largely removed: temporal reuse was +20% too bright and
  spatial reuse +41–60%, and both are now within a few percent. Reservoirs that
  found nothing keep their history weight, spatial neighbours are shadow-tested
  from their own surface the way RTXDI does it (`pt_restir_spatial_vis`), and
  the spatial result feeds shading only instead of being fed back into the
  history, where it compounded. Switching ReSTIR on also turns on one spatial
  sample.
* **ReSTIR GI** (`pt_restir_gi`, menu: *ReStir Global Illumination*, off by
  default, about 0.2 ms). The first diffuse bounce becomes a sample that is
  reused across frames, so a bounce that found the lit wall keeps lighting the
  pixel for several frames instead of being thrown away. Temporal reuse only;
  `pt_restir_gi_m_clamp` sets the history length and `pt_restir_gi 2` shows it.
  Never used in photo mode.
* **Multi-bounce lighting from a world-space radiance cache** (`pt_sharc`,
  menu: *multi-bounce lighting*, off by default, about 0.5 ms). An
  implementation of NVIDIA's SHaRC: a few rays per frame (`pt_sharc_stride`)
  walk up to `pt_sharc_bounces` bounces and store what they find in a hashed
  voxel grid, and the last bounce of every ordinary path reads the cache
  instead of stopping, so light keeps bouncing further than the path tracer can
  afford to trace. Voxels are sized by screen footprint (`pt_sharc_voxel_px`),
  and `pt_sharc_jitter` and `pt_sharc_min_dist` keep the grid from showing as
  blocks or leaks. `pt_sharc_scale` (default `250`) is a deliberate artistic
  gain: Quake's textures are dark enough that physically correct extra bounces
  add well under 1%. Debug views: `pt_sharc 3` the cache itself, `4` lookup hit
  rate, `5` indirect light only.
* **Full materials at the indirect bounce** (`pt_bounce_material`, on by
  default). The original renderer shaded every bounce hit as plain grey paint —
  base colour at a fixed mip, no normal map, roughness 1, no specular — so
  metal and glossy surfaces bounced light like matte walls. Bounces now get the
  real material, with a ray-cone texture LOD.
* **See-through glow in glossy reflections** (`pt_bounce_transparent`, on by
  default). Glowing see-through surfaces, such as Quake III's additive console
  rings, used to show only in perfect mirrors (`CHROME` with roughness under
  0.02). A glossy reflection now also picks up the glow of the nearest such
  surface in front of what it hits. It only adds light; whatever is behind the
  surface isn't dimmed. `0` turns it off.
* **Underwater screen warp** (`pt_water_warp`). Unlike the original's
  post-process resample, this bends the *camera rays*, so it costs no sharpness
  through DLSS, has real off-screen geometry to bend in from, and never touches
  the HUD. Amplitude, frequency, speed, fade and the optional breathing zoom are
  all tunable; the defaults are calibrated against the software renderer's
  `D_WarpScreen`.
* **Submerged screen blend** scoped separately from the global one
  (`tm_blend_water_enable`, `tm_blend_water_vignette`).
* **Underwater murkiness** (`pt_water_density`, default `0.5`): how quickly
  light fades travelling through water, slime and lava. Lower sees further and
  brighter, higher is murkier. On Quake 1 maps it is multiplied by
  `pt_q1_water_density` (default `0.285714`, which is 0.10 / 0.35), so a
  slider at 0.35 acts as 0.10 there, but only while you are under the surface.
  Looking down into the water from above, it keeps the slider's own value.
  Quake 1 maps have few lights under water, and the murkiness that suits other
  maps leaves theirs pitch black. `1` makes Quake 1 the same as every other
  map.
* **Sky system**: `sky_type` selects between the procedural sky (Earth,
  Stroggos or [Mars](#mars-sky)) and each map's own sky (**overdrive**, `0`, in
  both the original game and the rerelease); `sky_use_map_skybox`
  controls whether rerelease maps show their
  authored skybox (`1`) or always the procedural one (`0`);
  `sky_map_sun_azimuth` / `sky_map_sun_elevation` place the sun on maps with no
  sun entity; `pt_sky_light_scale` scales the radiance a map skybox casts into
  the level. A **time of day** other than *custom* (`sun_preset`) fixes the
  sun's position itself, so the elevation and azimuth sliders only appear on
  *custom*; *noon* puts the sun straight overhead.
* **Animated sky and a moving sun** (`sun_animate`). The sun tracks across the
  sky in real time, taking the whole sky — colour, horizon, god rays and the
  light the level is actually lit by — with it. `sun_animate_step` sets the
  speed. The original throttled variant is still selectable for the old
  behaviour; the default path updates smoothly, because the sun angle is
  recomputed per frame regardless and the sky is only re-rendered when the angle
  has moved enough to matter — and then a slice a frame (`sky_update_slices`,
  24 by default), so the re-render never lands in one frame as a 4-5 ms spike.
  Anything you can see change at once (a new map, a menu setting) still
  re-renders the whole sky in one frame.
  `sky_map_sun_animate` turns it on for a single map, and the base-game maps
  ship with sensible sun tracks.
* **Reconstructed vertex normals on alias models** (`pt_model_smooth_normals`,
  on by default). A `.md2` does not store a normal — it stores one byte per
  vertex, an index into the 162-entry `bytedirs` table, so neighbouring vertices
  across a curved surface snap to the *same* entry and the interpolation has
  nothing to interpolate. That is the faceted 1997 look, and it survives into
  the path tracer because the shaders interpolate whatever the model gives them.
  This pass reconstructs the normal each vertex was rounded from, as the
  angle-weighted average of the adjacent faces, welding split UV-seam copies by
  position so no seam lights up. Hard edges survive:
  `pt_model_smooth_angle` (default 60°) is a crease threshold read against the
  authored normal, so a gun barrel meeting its receiver stays sharp. Set
  `pt_model_smooth_normals 0` for the exact original shading.
* **Texture filtering, including a colour-only nearest mode** (`pt_nearest`).
  `0` filtered, `1` nearest magnification with linear mips and anisotropy —
  crisp texels up close with no shimmer at distance — and `2` nearest with mip 0
  only, crisp and noisy. `3` and `4` are the same two applied to the **albedo
  and emissive maps only**, leaving normal, roughness and metallic filtered.
  That split is worth having: the data maps are shading input sampled per hit,
  and point sampling them quantises the surface itself — a normal map that steps
  between texels lights a smooth wall in flat facets and makes every highlight
  crawl as the camera moves, which is not what "I want to see the pixels" asks
  for. `3` is the one to pick for a pixelated look that still shades cleanly.
* **Parallax occlusion mapping (height maps)** (`pt_pom`, on by default). Give a
  material a height map and its surface gets real depth: bricks stand proud of
  the mortar and grates look recessed, with the texture shifting correctly as
  you move around it. It works like RTX Remix, and Remix values carry over.
  To use it:
  1. Paint a greyscale height map for the texture: **white is raised, black is
     sunken**. Only the red channel is read.
  2. Save it beside the texture as `<name>_height.tga` (in `overrides/` or next
     to the original texture). It is picked up automatically — no `.mat` entry
     needed. Or name it explicitly with `texture_height` in a `.mat`.
  3. Tune the depth per material with `displace_in` (how far black sinks below
     the surface, default `0.05`) and `displace_out` (how far white rises above
     it, default `0`). Both are in texture-repeat units: `0.05` is 5% of one
     tile of the texture, so the effect keeps its size however the texture is
     scaled on the wall.

  ```
  textures/e1u1/metal3_5:
      texture_height overrides/metal3_5_height.tga
      displace_in 0.08
      displace_out 0.02
  ```

  `pt_pom_scale` multiplies every material's depth at once, and
  `pt_pom_max_steps` (default `32`) trades cost for smoother deep displacement.
  Only the texture lookup moves: silhouettes and shadows still come from the
  flat surface. For a texture drawn once on its face rather than tiled (a light
  fixture, a sign), add `displace_clamp 1`. At grazing angles the trace then
  stays inside that one tile instead of running into the neighbouring copy and
  showing the feature twice. Raised relief (`displace_out`) also fades back to
  flat between `pt_pom_fade_start` and `pt_pom_fade_end` (default 40° to 75° from
  the surface normal), because POM can't show something sticking out past the
  edge of its face. Sunken relief never fades. See [Attributes](#attributes-1).
* **VRAM reduction** of up to ~3 GB versus upstream, plus `pt_blas_fast_trace` /
  `pt_tlas_fast_trace` build-quality switches and a resizable animated primitive
  buffer (`pt_primbuf`).
* Assorted correctness fixes: reflection/refraction checkerboard interleave,
  glass with multi-bounce reflections, stochastic secondary glass rays
  (`pt_glass_secondary_stochastic`), light transfer onto metallic surfaces, and
  crashes in `vid_restart` with DLSS active.

## Simulated fire and smoke (NVIDIA Flow)

Explosions, the BFG's plasma and rocket trails can be simulated by **NVIDIA
Flow 2**, NVIDIA's gas solver (advection, combustion, vorticity and pressure on
a sparse grid). It runs as compute on the game's own GPU device and queue —
Vulkan, or on the [Direct3D 12 renderer](#direct3d-12-renderer) a Direct3D 12
backend for Flow written for this project — and the path tracer marches the
result. The fire is a volume in the
room rather than a flat sprite: it has depth, it shows in mirrors, glass and
water, and it burns out into smoke that rises, drifts and fades.

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/quake043.jpg)

*Rocket explosions lighting the room (photo mode).*

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/quake045.jpg)

*A BFG blast: a cloud of green plasma throwing out jets.*

* **Explosions** (`cl_flow_explosions`): a rocket or grenade makes a fireball
  of burning fuel that goes from white-yellow through orange to grey smoke in
  about a second and a half. The BFG's blast is a flower of plasma puffs with
  thin jets thrown a couple of hundred units out, after the BFG impacts in
  NVIDIA's RTX trailer, and each of its laser zaps leaves a small burst of
  plasma. `1` adds the simulation to the classic fireball, `2` replaces the
  fireball, `0` is off.
* **Light** (`pt_flow_lighting`): the glowing gas is gathered into up to eight
  lights that follow the fire, in place of the classic explosion light, so the
  room is lit from where the fire actually is. The smoke scatters that light,
  with Flow's self-shadow toward the brightest of them.
* **Smoke lit by the world** (`pt_flow_env`): the smoke takes its light from
  the sun, the sky and the map's lights, traced from a grid of probes around
  it, instead of being one flat colour. Needs the ray query API.
* **Collision** (`pt_flow_collision`): walls, floors and ceilings hold the
  smoke in instead of letting it drift through. Costs about 0.4 ms while
  there is smoke.
* **Rocket trail** (`cl_rocket_flame`): `1` is a small simulated fireball at
  the rocket's tail that cools into a column of smoke (the particle flame
  stands in while the simulation is full), `2` a particle flame with a little
  smoke, `0` the classic smoke and falling sparks.
* **Grenade trail** (`cl_flow_grenadetrail`): `1` is simulated smoke along a
  grenade's flight, thick where it leaves and thinning out like the classic
  trail (the classic particles stand in while the simulation is full), `0`
  the classic particles.
* **Railgun trail** (`cl_flow_railtrail`): `1` is simulated gas in place of
  the trail's particles, a cyan-blue spiral that glows and cools into wisps
  round a thread of pale smoke (the classic particles stand in while the
  simulation is full), `0` the classic particles. While it is on, **railgun
  trail fade time** (`pt_flow_rail_fade`) lets it linger longer than the
  1.4 seconds it is tuned to, up to 5; a longer fade holds the simulation
  pool longer, so a quick second shot may go to particles.
* **Plasma beam** (`cl_flow_heatbeam`): `1` makes the beam simulated gas: a
  hot yellow-orange core in place of the beam model, rings of heat running
  out along it that start white-hot and cool through yellow and orange to
  smoke, and a hot spot burning off smoke where it hits - or, with **plasma
  beam impact** set to fire (`cl_flow_heatbeam_fire`), what it hits set
  alight: a wall bursts into flames where the beam is on it (size
  `cl_flow_heatbeam_fire_size`, white-hot heart `cl_flow_heatbeam_fire_core`),
  a monster or player burns over its top half and dies down once the beam moves off
  (`cl_flow_burn_after`, 1.5 s), and the gibs it blows off burn and go out
  into smoke (`cl_flow_gib_burn`, 3 s). **Plasma beam trails**
  (`pt_flow_heatbeam_trails`) is off by default: the gas stays with the
  weapon as you sweep it. On, it leaves glow and smoke where it was, which
  costs a lot while strafing. The
  model is still drawn past the first 1024 units of a long beam, and it still
  lights the room (the classic beam and rings stand in while the simulation
  is full). `0` is the classic beam and rings.
* **Gib fire and smoke** (`cl_flow_gib_effects`): `1` sets some of the gibs
  a rocket, grenade or exploding barrel blows off alight, at random (about
  one in three, `cl_flow_gib_fire_chance`), burning like the plasma beam's
  gibs and going out into smoke; and the railgun's gibs smoke with no flame,
  in the air and on as they lie (`cl_flow_gib_smoke`, 4.25 s). `0` off.
* **Under water** (`cl_explosion_water`): an explosion keeps a flame and
  lights the water yellow-white. `1` is a smaller simulated flame when Flow
  draws the explosions, `2` always the classic fireball, `0` the classic
  fireball and light.

| cvar | Default | Notes |
|---|---|---|
| `cl_flow_explosions` | `2` | `0` off, `1` with the classic fireball, `2` instead of it. |
| `cl_rocket_flame` | `1` | `0` classic, `1` simulated, `2` particles. |
| `cl_flow_grenadetrail` | `1` | `0` classic, `1` simulated. |
| `cl_flow_railtrail` | `1` | `0` classic, `1` simulated. |
| `pt_flow_rail_fade` | `1.4` | Seconds the simulated railgun trail takes to fade, 1.4 (the shortest) to 5. |
| `cl_flow_heatbeam` | `1` | `0` classic beam and rings, `1` simulated. |
| `cl_flow_heatbeam_fire` | `0` | Where the simulated plasma beam hits: `0` a hot spot, `1` fire. |
| `pt_flow_heatbeam_trails` | `0` | `0` the simulated plasma beam stays with the weapon, `1` it leaves glow and smoke behind as it is swept. |
| `pt_flow_heatbeam_lean` | `1` | With trails off, the plasma beam skips the simulation work it never shows (moving the gas, the room kept round it); `0` runs it all, for comparison. Same picture. |
| `cl_flow_gib_effects` | `1` | Explosions' gibs sometimes catch fire, the railgun's smoke. |
| `cl_explosion_water` | `1` | `0` off, `1` simulated, `2` classic. |
| `pt_flow_lighting` | `1` | The fire and plasma cast light. |
| `pt_flow_env` | `1` | Smoke lit by the world. |
| `pt_flow_collision` | `1` | Smoke collides with the world. |
| `pt_flow_collision_layers` | `1` | Collision only for the effects with gas this frame; `0` for all of them, as before. Same picture. |
| `pt_flow_march` | `31` | Shortcuts in the march through the volume, as bits (`1` light read once a step, `2` two steps at a time, `4` and `8` empty space passed quickly, `16` pixels with no gas in front not marched at all); `15` leaves out the last, `0` all of them, for comparison. Same picture. |
| `pt_flow_max_blocks` | `3584` | The simulation pool, 512 to 4096 blocks; about 0.45 MB of video memory a block, taken whether used or not. |
| `pt_flow_cell_size` | `3` | Cell size in units for the explosions, the BFG, bubbles and the rocket and grenade trails. Half the size takes eight times the blocks. |
| `pt_flow_rail_cell_size` | `0.5` | The railgun trail near the view. |
| `pt_flow_rail_far_cell_size` | `1.5` | The railgun trail beyond `pt_flow_rail_lod_distance` (256). |
| `pt_flow_heatbeam_cell_size` | `1` | The plasma beam. |
| `pt_flow` | `1` | `0` skips Flow when the renderer starts. |

The simulation steps 60 times a second (`pt_flow_rate`) at the start of the
frame. The volume is marched per pixel at render resolution, in the primary
and reflection passes, before DLSS, which denoises and upscales it with
everything else. The GPU profiler (`profiler 1`) has *flow simulation* and
*flow smoke lighting* rows; `pt_flow_profile 1` prints Flow's own passes
and their GPU time once a second (FLOWPROF lines in the console).

Flow needs the RTX renderer and `nvflow.dll` and `nvflowext.dll` beside
`q2rtx.exe`. The release package includes them, with their licence (BSD-3) in
`licenses/nvidia-flow/`; for your own build, `setup/build_flow.py` builds them
from NVIDIA's source. Without them the game runs as before and the options
stay hidden; the read-only `flow_available` and `flow_env_available` say what
was found. Windows only for now.

In the menu: **options** → **effects setup**.

## Motion blur

Screen-space motion blur driven by the path tracer's own motion vectors, built
to mirror RTX Remix's post-effect (`rtx.postfx.*`): the shutter is open for some
fraction of each frame, and every pixel gathers the colour along the path its
surface swept across the screen during that time.

It runs between the temporal resolve and bloom — after the denoiser, so it
smears the resolved image instead of sampling noise, and before bloom, so a
moving light streaks and then blooms along its streak. With DLSS it runs *after*
the upscale; blurring at render resolution first would hand DLSS exactly the
soft edges its sharpening exists to fight.

Taps are weighted by McGuire's reconstruction filter rather than box-averaged,
so a fast foreground object does not drag a halo of background along with it,
and a static object standing in front of a blurred one keeps its silhouette.

| cvar | Default | Notes |
|---|---|---|
| `pt_motion_blur` | `0` | Master switch. |
| `pt_motion_blur_strength` | `0.5` | Shutter open time as a fraction of the frame — Remix's `exposureFraction`. `1` smears a surface across its entire per-frame movement; much above `0.7` reads as smeared rather than fast. |
| `pt_motion_blur_samples` | `12` | Taps along the swept segment, and the cost knob. Below ~8 a fast pan shows the taps as separate ghosts; above ~24 nothing visibly improves. |
| `pt_motion_blur_max` | `0.05` | Longest blur allowed, as a fraction of screen height — Remix's `blurDiameterFraction`. A safety rail rather than a quality setting: a teleport or a respawn produces a screen-long motion vector, and this stops that one frame becoming a full-screen smear. |
| `pt_motion_blur_dynamic` | `0.5` | How much of a pixel's *object*-induced motion is discarded before blurring — Remix's `motionBlurDynamicDeduction`. `0` blurs everything by its true screen motion, which is the physically honest answer and also what makes a strafing enemy hardest to track. Separating the two shares needs the camera-only motion field, reconstructed per pixel from the depth buffer and the previous view matrix, so `0` is also the cheapest setting. |
| `pt_motion_blur_jitter` | `1.0` | Dithers the tap positions, turning the ghosting a fixed tap comb leaves into grain. Costs nothing. |
| `pt_motion_blur_min_px` | `0.5` | Motion shorter than this many pixels is passed through untouched, so a still image is never permanently softened. |
| `pt_motion_blur_soft_z` | `32` | Depth difference, in world units, over which the foreground/background test fades from certain to even. Roughly waist height, which is the scale separating "two surfaces" from "one surface at an angle" in this game's geometry. |
| `pt_motion_blur_fps_ref` | `0` | Frame-rate independence, off by default. The blur is a fraction of the *per-frame* displacement, so at a fixed camera speed it is twice as long at 30 fps as at 60 — physically correct, and what Remix does, but it means the look changes whenever the frame rate does, and is strongest exactly when the machine is struggling. Set a reference rate and the blur is scaled to what it would have been there instead. `0` keeps the physical behaviour. |

In the menu: **graphics settings** → **motion blur**, with strength, quality,
*hold moving objects sharp* and *maximum blur length* appearing underneath it
once it is switched on.

## Chromatic aberration

Lateral colour, the fringe a real lens leaves because glass bends each
wavelength by a slightly different amount: the red image is drawn a little
larger than the blue one, so a bright edge picks up a red fringe on its outer
side and a blue one on its inner side. Nothing moves at the centre of the
screen, and the spread grows in proportion to the distance from it.

The fringe is a smooth rainbow rather than three stacked copies. The pass
samples a continuous blue-to-red ramp, with roughly one tap per pixel of spread,
and normalises each channel so flat white and grey areas come out untouched.
Green is read from the pixel itself, so the picture keeps its geometry.

It runs after the temporal resolve and motion blur, before bloom and tone
mapping, on the still-linear frame. With DLSS it runs after the upscale, so DLSS
never sees the fringe and resolves it away as aliasing. The HUD is drawn later
and is never touched. RTX renderers only (Vulkan and Direct3D 12).

| cvar | Default | Notes |
|---|---|---|
| `pt_chromatic_aberration` | `0` | Master switch. |
| `pt_chromatic_aberration_amount` | `0.005` | How far the whole spectrum has spread at the screen corners, as a fraction of screen height (capped at `0.05`). The red and blue fringes sit about two thirds of this apart — about 7 pixels at 4K for the default (the slider's 0.50%). |

In the menu: **options** → **screen setup** → **chromatic aberration**, with
*aberration strength* appearing underneath it once it is switched on.

## Film grain

Monochrome grain that changes only brightness, so colours keep their hue. It is
strongest in the mid-tones and fades out toward black and white: blacks stay
black instead of turning grey, and highlights don't clip. The grain is the same
size on screen at any resolution.

It is added in the final copy to the screen, after tone mapping, FSR, DLSS and
frame generation, and before the HUD. DLSS and frame generation never see it,
every frame shown gets fresh grain (generated frames included), and the HUD
stays clean. RTX renderers only (Vulkan and Direct3D 12).

| cvar | Default | Notes |
|---|---|---|
| `pt_film_grain` | `0` | Master switch. |
| `pt_film_grain_intensity` | `0.04` | How far a mid-grey pixel moves on average, as a fraction of full brightness in sRGB terms (the slider's 4%; capped at `0.5`). |

In the menu: **options** → **screen setup** → **film grain**, with *grain
intensity* appearing underneath it once it is switched on.

## CRT filter

Shows the game through an old tube screen. Like film grain, it is applied in
the final copy to the screen, after frame generation and before the HUD, which
stays sharp. Grain, if it's on too, goes on top.

- **Low** feeds the tube 240 lines, as 320x240 had, and looks like a TV: a soft
  signal, thick scanlines, a coarse phosphor mask and more glow.
- **Medium** feeds it 480 lines, as 640x480 had, and looks like a VGA monitor.
- **High** keeps the game's own resolution, with the tube face and mask but no
  scanlines. At 2160 lines they would sit a pixel apart and turn to moiré.

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/quake022.jpg)

*Low: 240 lines, like a TV.*

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/quake032.jpg)

*Medium: 480 lines, like a VGA monitor.*

Pixels stay square, so on a 16:9 screen low is 427x240 rather than 320 columns
stretched wide. The low-resolution picture is the frame averaged down, so it
looks like the game rendered at that resolution with perfect anti-aliasing.
Each scanline is drawn as a beam, wider where the picture is bright, so dark
areas show black gaps between lines and highlights fill them in. Average
brightness is kept, so the game gets no darker. The mask is red, green and
blue stripes (an aperture grille). The curvature follows Timothy Lottes'
public-domain CRT shader. RTX renderers only (Vulkan and Direct3D 12).

| cvar | Default | Notes |
|---|---|---|
| `pt_crt` | `0` | 0 off, 1 low (240 lines), 2 medium (480 lines), 3 high (native resolution). |
| `pt_crt_curvature` | `0.5` | How far the tube face bulges and how round its corners are, 0 (flat) to 1. |

In the menu: **options** → **screen setup** → **CRT filter**, with *screen
curvature* appearing underneath it once a mode is picked.

## Volumetric fog and atmosphere

The remaster authors fog on `worldspawn` — 67 of the 76 in-scope maps set height
fog and 49 also set a plain distance fog. KEX renders that as an analytic
per-pixel tint computed from depth and height: a filter over the framebuffer that
cannot be lit and casts nothing. Overdrive feeds the same authored numbers into
the **density of a real scattering medium** instead.

`cl_fog` is a switch: the fog is volumetric, or there is none.

| `cl_fog` | What it does |
|---|---|
| `0` | No fog. Under the physical sky the original Quake II RTX sun shafts still show; `gr_enable 0` turns those off too. |
| `1` | **Volumetric fog**: a real medium lit by the sun, the sky and every light in the map, each sampled with its own occlusion ray, so inverse square falls out of the pdf and walls cast shadows into it. |

It is on by default, in the remaster and the classic campaign alike. A map with
no fog of its own gets an even white medium, so it looks the same in both. Older configs' `cl_fog 2` and `3` now read
as `1`.

**The map's fog sets the shape, not the brightness.** The authored density is
normalised, so it decides where the fog is thick and where it is thin. How bright
the fog is comes only from six knobs, one per kind of light, plus each light's own
[volumetric scale](#volumetric-scale-how-much-fog-a-light-makes):

| cvar | Default | What it scales |
|---|---|---|
| `pt_fog_scale_sun` | `0.2` | sunlight under the physical sky: the shafts through windows and openings |
| `pt_fog_scale_skybox` | `0.01` | the sky's own light: the soft glow under open sky, under a map's skybox (and the physical sky when `pt_fog_sky_sun_only 0`) |
| `pt_fog_scale_emissive` | `0.2` | the map's emissive surfaces, which are most of its lights |
| `pt_fog_scale_dynamic` | `0.2` | weapon fire, muzzle flashes, flares, the flashlight and placed lights |
| `pt_fog_scale_model` | `0.2` | lights on models |
| `pt_fog_lava_scale` | `1.0` | lava's glow in the air above it; how lava lights the room is unchanged |

`pt_fog_sky_sun_only` picks how the physical sky lights the fog: `1` (fast) is the
sun's shafts through the shadow map only; `0` (accurate, the default) adds the
sky's own light, with a traced ray per fog cell so it clips crisply under roofs. The rerelease's
map cfgs tune the six knobs per map with `mapcvar`.

**The froxel grid** (`pt_fog_froxel`, on by default) is what `cl_fog 1` renders
in. It is a 160 × 88 × 128 view-frustum-aligned volume — screen-space in X and Y,
and *exponentially* distributed in Z, because a linear slice distribution would
spend most of its cells on distance nobody can resolve. That is ~1.8M cells
against the tens of millions of light evaluations a per-pixel march costs, and
because each cell is a fixed point in view space, last frame's result can be
reprojected into this one, which is what removes the noise
(`pt_fog_froxel_history`, rate-corrected by `pt_fog_froxel_history_hz` so the
*time* constant stays fixed whatever framerate the machine runs at).
`pt_fog_froxel 0` falls back to the old per-pixel march, kept for comparison.

The grid's size is a setting (fog menu, live, archived):

| cvar | Default | Range | What it does |
|---|---|---|---|
| `pt_fog_froxel_grid` | `1` | `0.5`–`2` | scales X and Y (160 × 88 at 1). Finer cells keep the glow tighter around a light and shaft edges sharper; the noise gets finer-grained, not weaker. Cost and VRAM go with the square |
| `pt_fog_froxel_slices` | `128` | `32`–`256` | Z, the slices away from the eye. This is the *noise* axis: every view ray sums one sample per slice, so doubling it halves the variance. Cost and VRAM go with the count |

The grid takes 80 bytes a cell (~144 MB at the default size). Changing either
waits for the GPU once and remakes the volumes, so the fog fades back in over
about a history length.

Also in the fog system:

* **ReSTIR for the froxel grid** (`pt_fog_restir`) — a cell borrows which *light*
  its neighbours' candidate draws picked, then still traces its own visibility
  ray on the winner. It costs no extra rays and, unlike the spatial blur, does
  not soften the sky shafts.
* **Real occlusion** (`pt_fog_light_shadow`) so fog is no longer lit *through*
  walls, floors and roofs — this is what makes a glow pool around a fixture
  instead of appearing above the roof it is under. Affordable in the grid: one
  ray per cell.
* **Per-light volumetric scale**, RTX Remix's `volumetricRadianceScale`. See
  [Volumetric scale](#volumetric-scale-how-much-fog-a-light-makes).
* **Real extinction** (`pt_fog_extinction`, `pt_fog_opacity`) so a long ray
  saturates instead of accumulating without bound, a density ceiling
  (`pt_fog_density_max`), scattering directionality (`pt_fog_eccentricity`), a
  shadowed-ambient term (`pt_fog_ambient`) and soft sky clearance
  (`pt_fog_sky_soften`).
* **Firefly clamping** (`pt_fog_firefly`) — RTX Remix's
  `froxelFireflyFilteringLuminanceThreshold`. Lower this first if the fog looks
  blotchy.
* **Fog in reflections** (`pt_fog_froxel_reflect`) — `0` grid, stopped at the
  reflecting surface; `1` the march's two-pass result, complete but noisy.
* **Fog with DLSS Frame Generation**, which needed its own fixes.
* **Fog in photo mode** (`pt_fog_accum_march`, on by default). Accumulation
  skips the froxel grid and its upsample and marches the fog per pixel at full
  resolution instead, so a converged screenshot has no grid in it.
* **Stability**: a non-finite value in a single light's in-scatter could
  poison the whole volume — the fog would collapse to nothing or turn to white
  noise. Those values are now caught before they spread. Sky fog no longer
  leaks into indoor areas.
* **Rerelease level fog** (`cl_fog_rerelease`, off by default; "rerelease
  level fog" on the fog page). It makes rerelease maps follow the rerelease's
  own fog rules:
  * its `trigger_fog`s, which change the fog as the player moves;
  * its height fog colours;
  * no height fog when a map gives no falloff;
  * the distance fog drawn in its own colour.

  Off keeps each map's starting fog, which the map cfgs are balanced for. Turn
  it on for one map with `mapcvar cl_fog_rerelease 1` in that map's cfg.
* A large set of `pt_fog_*` diagnostics (`_debug`, `_isolate`, `_log`,
  `_history_clamp`, `_history_hold`, `_const_src`, `_printf`) left in place
  deliberately; they are bisection tools, not settings.

In the menu: **effects** → **map fog and volumetrics...** holds the switch, the
six knobs and the physical sky's fog quality, and shows only the switch while fog
is off.

## Quake II (2023 rerelease) support

The remaster's data is loaded from the `rerelease` game directory, straight out
of `pak0.pak` — nothing has to be unpacked. What is supported:

**Maps and geometry**
* All rerelease campaign maps, including the *Call of the Machine* (`mgu*`) set.
  BSP compatibility, mover paths, `func_train` on non-rerelease maps, skyboxes,
  and a long list of brush and lighting oddities across the set.
* `skyautorotate` on `worldspawn`.
* The rerelease's **`dynamic_light` entities** (`cl_dynamic_lights`): 870 of them
  across the 70 non-N64 maps, and they *are* the lighting of those levels. Read
  on the client out of the BSP entity lump and handed to the path tracer as a
  real sphere or spot light — `shadowlightradius`, `shadowlightintensity`,
  `shadowlightconeangle`, `_color`, `shadowlightstyle`, plus an aim entity for
  directional lights. `cl_dynamic_light_scale` and `cl_dynamic_light_cone` tune
  them globally; `cl_dynamic_lights_exclude` drops specific ones.
* **Navigation meshes** (`.nav`, version 6 — all 142 campaign maps) so the
  remaster's monsters path the way they are meant to.
* **Per-map fog** from `worldspawn` — see above.

**Models and animation**
* **MD5 skeletal models** (`cl_md5_models`), falling back to the `.md2` per
  model. `skinnum` keeps selecting the same skin it always did, because the skin
  list is read from the classic model. Normals corrected, and the material system
  learned to carry Q2RTX's hand-authored PBR *tuning* onto the re-unwrapped MD5
  skins — see [MD5 scalar inheritance](#md5-scalar-inheritance). OpenGL and
  the software renderer draw them too, skinned on the CPU.
* `cl_classic_railgun` keeps the classic railgun shape instead of Q2RTX's
  redesigned one.

**Presentation**
* **HD cinematics** (`cl_hd_cinematics`) — the remaster's Theora `.ogv` videos,
  decoded through vendored `libogg` / `libvorbis` / `libtheora`, with audio-clock
  sync, a catch-up budget, a stall watchdog and `cl_hd_cinematics_stats` for
  playback health. The classic 14 fps `.cin` path is untouched.
* **Localized strings** (`g_localize.c`). Rerelease maps store keys, not text —
  `"message" "$map_you_have_found_a_secret"` — and there are 1481 of them across
  827 distinct keys. `localization/loc_english.txt` is used when present
  (including read straight out of `Q2Game.kpf`); otherwise the key is turned back
  into English, which is accurate for effectively all of them. Resolved once at
  spawn, in `ED_NewString`, so it costs nothing at display time.
* **Music playback** from the remaster's `music/` folder alongside the classic
  OGG support.
* **Surface-dependent footsteps** (`cl_footstep_materials`). The remaster ships
  3909 `textures/<name>.mat` files naming one of 15 sound sets — `clank`,
  `glass`, `boot`, `mech`, `wood`, `step`, `splash`, `grass`, `tile`, `carpet`,
  `energy`, `snow`, `junk`, `meat`, `flesh`. The game DLL is not involved, so
  nothing here affects gameplay, prediction, or old demos. A monster's steps
  play at half volume and idle attenuation, as the rerelease plays them.
* **Rerelease muzzle flashes** (`cl_muzzleflash_models`) — a starburst model at
  the muzzle rather than only a dynamic light, in first and third person, with
  aim, offset, scale, brightness and duration cvars.
* **The weapon and item wheels** (`cl_itemwheel`) — the remaster's radial
  selectors: hold `+wheel` for weapons (with their ammo counts) and `+wheel2`
  (or the inventory key) for equipment. Holding one slows the game to `cl_itemwheel_slowmo`
  (default 0.25) rather than pausing, blurs the scene behind it
  (`cl_itemwheel_blur`), and picks by direction rather than by cycling.
  `cl_itemwheel_sens` scales pointer sensitivity and `cl_itemwheel_x` places it
  horizontally.
* **The rerelease HUD extras** (`cl_rerelease_hud`, Screen menu "rerelease
  hud"): hit markers, directional damage indicators around the crosshair, held
  key icons, the low ammo warning, and a powerup timer that shows whichever
  powerup runs out first (IR goggles, cloak, silencer and spheres included).
* **Typed-out centre messages** that queue up behind each other rather than
  replacing each other (`scr_printspeed` per character, 0 for instant;
  `scr_centertime` now counts from the last character), and the **end of unit
  table** of levels, kills, secrets and times over the intermission that ends
  each unit.
* **`misc_flare` coronas** (`cl_flares`, off by default - the star-shaped fake
  lens flares the remaster's maps put on lamps), the rerelease **weapon wheel / weapon
  bar** (`cl_weaponbar`, `cl_weaponbar_hold`, `cl_weaponbar_time`), **boss health
  bars** (`scr_health_bars`), the item-name readout, the flashlight,
  `misc_camera`, the tracker's bubble effect, and lava and emissive surfaces the
  remaster expects to glow.

**Game logic**
* Rerelease monsters and behaviours: **shambler**, **arachnid**, **gunner
  commander**, **guardian**, **stalker**, **widow** and **widow2**, **carrier**,
  **gekk**, **fixbot**, **turret**, soldier variants, and the *Ground Zero* /
  *The Reckoning* monster sets. The rerelease **dodge system**, ledge jumps,
  ground pounds, and a long list of AI fixes — including for the base-game
  monsters that the rerelease changes had broken.
* **Rogue and Xatrix content merged into the single `baseq2` game library**
  (`g_rogue.c`, `g_rogue_items.c`, `g_sphere.c`, `g_xatrix.c`), so *Ground Zero*
  and *The Reckoning* are playable without swapping game DLLs.
* **Campaign selection in the menu**: the main campaign, *Call of the Machine*
  (straight into the hub, no intro cinematic), *The Reckoning* and *Ground Zero*.
* **Weapon switching**: `g_quick_weapon_switch` (the rerelease's 20 Hz raise and
  lower plus `weapons/change.wav`) and `g_instant_weapon_switch`. Neither is
  latched, so the menu toggle takes effect immediately.
* **Gravity zone brushes** — `trigger_gravity` with the rerelease's `TOGGLE`,
  `START_OFF` and `CLIPPED` spawnflags, so a map can switch a low- or
  zero-gravity volume on and off mid-level instead of only setting it once.
  A missing `gravity` key is treated as "not specified" rather than as zero,
  which is what `mguhub`'s `0.5` needs to mean half gravity and not none.
* Rerelease items, entities and spawn functions, autosave timing
  (`g_auto_save_min_time`), tracker drag/lift (`g_tracker_drag`,
  `g_tracker_lift`), and the save-game format work to carry all of it.
* **Soldier dodging checked against id's rerelease source.** As in the
  rerelease, soldiers react only to *projectiles* — blaster, hyperblaster,
  grenades, rockets, BFG and the expansion weapons — never to hitscan. A chest-
  or head-high bolt makes them crouch; a low one makes them sidestep. A high
  shot that catches a blaster or shotgun soldier in its run-and-shoot makes it
  trip, and if it still faces you it fires from the ground. Machinegun soldiers
  never trip, as in id's code. id tuned the dodge rolls for a 40 Hz server;
  they are rescaled for this engine's 10 Hz so soldiers react as often as they
  do in the rerelease.
* The rerelease's **per-monster gib parts** — the arms, heads, chests and guns
  each monster breaks into — and further monster navigation fixes.
* Gameplay changes made early in this fork's life are **gated behind menu
  options**, so a fresh install plays with stock behaviour.

## Demo playback

Both demo formats play, from one client: the classic protocol 34/35/36 `.dm2`
files, and the **Quake II 2023 remaster's own demos** — including the seven id
ships with it (`demo1`, `demo2`, `rdemo1`, `rdemo2`, `xdemo1`–`xdemo3`).

The remaster runs on KEX, which writes a protocol of its own: 2022 in every
shipped `.dm2`, 2023 on the wire. It is recognisably Quake II — same message
framing, same delta compression — but every structure it carries has been
widened and the tables they index into have moved. Rather than grow a second
engine inside the client, [`src/client/kexdemo.c`](src/client/kexdemo.c)
translates a KEX message stream into the state the existing client already knows
how to render, once, at parse time. Nothing is ever written back: this client
still records and serves 34/35/36.

* **Configstrings** are remapped — KEX raised `MAX_MODELS` to 8192 and inserted
  a shadow-light table, so every section sits at a different index.
* **Entity states** carry float origins, 64-bit effects, and per-entity alpha,
  scale, owner, old_frame and split-screen fields. Everything with a home is
  kept, including the alpha and scale this fork already had.
* **Protocol 2022's variable origin precision** is handled: an entity's origin
  is 32-bit float or 16-bit fixed point depending on its `solid`, and `solid` is
  itself delta compressed — so it has to be tracked per entity for the whole
  demo, with a separate baseline copy, because `U_REMOVE` returns an entity to
  its baseline and the delta that resurrects it is encoded against *that*.
* **`svc_configblast` / `svc_spawnbaselineblast`** are zlib streams with their
  own inflate state, separate from `svc_zpacket`'s raw deflate.
* Table overflows warn **once** rather than once per frame.

The format was derived by reading the streams rather than from headers, then
verified by parsing every `.dm2` id ships with the remaster end to end with no
byte left over. A demo whose map differs from the local copy says so and plays
anyway.

The startup attract loop plays the id logo, then one demo from each game in
turn - Quake II's `demo1`, Quake's first demo, Team Arena's `MPDEMO1`, each
only when its data is installed - then the rest in random order as the
remaster does (`cl_attract_random 0` keeps list order);
`demo <file>` plays one directly, and [photo mode](#photo-mode) works during
playback, so the free camera can be flown around a paused demo.

## Bot match

**Single player** now asks for the game first: *Quake II* and **bot match** in
the classic game, and *Quake II*, *Call of the Machine*, *The Reckoning*,
*Ground Zero*, *Quake II 64* and **bot match** with the remaster. A campaign
then asks for the difficulty; a bot match opens its own page instead:

* **Game mode**: deathmatch; **team deathmatch** (`teamplay 1`): red against
  blue, everyone in their team's uniform, team scores on the scoreboard, and
  friendly fire on or off; with the remaster, **capture the flag** (below); or
  **co-op**, the campaign with the bots on your side (below).
* **Teams**: in a team game, **teams...** sets which side you and each bot
  play on — red, blue, or **auto**, the default, which leaves it to the game:
  as the match starts it puts everyone on auto, you included, onto whichever
  side is short, so the teams come out even around any picks you made.
  **Even teams** puts everyone back on auto. A bot's row on the page shows its
  side once you give it one.
* **Maps**: the deathmatch maps of each set (the remaster's *The Edge* through
  *Overflow*, by their real names), **quake ii campaign** (all 39 campaign
  maps, *Outer Base* through *Final Showdown*, each of which has deathmatch
  spawns), or **any map** the game can find. Capture
  the flag has its own: the remaster's eight CTF maps, *McKinley Revival*
  through *Nexus CTF*.
* **Frag and time limits** (a **capture limit** in place of the frag limit for
  capture the flag), and the usual deathmatch flags.
* **1 to 15 bots**, each in a random skin from the ones id ships for the male,
  female and cyborg models (28, plus the remaster's Deaddude and three Insane
  skins), and named after it — `male/grunt` plays as Grunt. Custom models and
  skins downloaded from servers are left out.
  Each session starts with a new line-up, and **shuffle bots** rolls another.
  Each bot has its own skill: practice, easy, medium, hard, expert or nightmare.
* **Pick a bot**: Enter on a bot's row opens the bot picker, which shows it the
  way *Player setup* shows you — turning, animated, lit — while you step
  through every installed model and skin, custom ones included; the bot takes
  that skin's name. Left and right on the row still set its skill. In a team
  game it plays in its team's uniform whatever you pick; the skin gives it its
  name.

### Co-op with bots

**Co-op** in the game mode row plays a *Quake II* campaign map with the bots on
your side, at the difficulty you pick, starting from any of the campaign's 39
maps. The bots fight the monsters and never a player, and hold fire when one of
you is in the way. Friendly fire is the page's own setting, as in a team game.

Each bot follows the nearest player. It fights and picks up what it needs near
them, and leaves the megahealth, power armour and powerups, and any health or
armour a player is closer to, for the players. A bot left behind (a door it
can't open, a lift it missed, or back at the start after dying) appears beside
its leader, behind them where there is room. It also joins and respawns
there, never on a start where it would telefrag someone. Bots never take a
level's exit, so the players decide when to leave; a door that waits for every
player waits only for the people. The bots come along to the next level with
everything they carried.

### Capture the flag

`ctf 1` in a deathmatch game (the bot match page sets it) plays id's Threewave
CTF the way the remaster does, carried over from its source
(`src/rerelease/ctf/g_ctf.cpp`):

* **Flags**: take theirs from its stand and touch yours, on its stand, to
  capture. A carrier who dies drops it; the other team touches a dropped flag to
  take it, its own team to send it home, and an untouched one goes home on its
  own after 30 seconds. The carrier glows in the flag's colour and wears it on
  their back.
* **Scoring**: 15 for a capture and 10 to the rest of the team, and the
  remaster's bonuses — for returning the flag, fragging their carrier, defending
  your flag or your carrier, and the assists that lead to a capture.
* **Team spawns** at each team's base. Everyone wears their team's red or
  blue uniform: the remaster has them for the male, female and cyborg models,
  and a custom model without one plays as a male in the uniform.
* **Techs**: the *Disruptor Shield* (half damage), *Power Amplifier* (double
  damage), *Time Accel* (fires twice as fast) and *AutoDoc* (health and armour
  back up to 150). One at a time; they appear around the map, and one nobody
  takes moves after a minute.
* **Grappling hook**: everyone has one. Hold fire to throw it and be pulled to
  where it lands; let go to drop off.
* **HUD**: each team's flag — home, taken, or dropped — and captures, your
  team, the flag you carry and your tech; captures on the scoreboard.

Bots play it too. Every third bot on a team defends its flag; the rest arm
themselves and go for the enemy flag, then run it home. Any bot near its own
dropped flag returns it; when the other team has the flag, the defenders and
any attacker nearby hunt the carrier, and a carrier is the first thing a bot
shoots at. Bots take techs but don't use the grappling hook.

The match mode, voting and admin menus of id's CTF are not carried over. CTF
needs the remaster's maps and media, so the classic game doesn't offer it.

The remaster's source ships the hooks for its bots but not the bots — they
lived in the closed KEX engine — so these are written here, against the data
it does ship: the six skill levels (`bots/settings_PC.txt`: aim speed and
smoothing, reaction time, field of view, hearing, how far they lead a target,
when they go for health and armour), the weapon ranges and priorities
(`bots/weapons.txt`), and the navigation meshes of every deathmatch map. A map
without a mesh — every map in the classic game, and any custom map — gets one
built as it loads.

Bots are real players to the game: they run, jump, ride lifts, take
teleporters, swim, pick up items, fight at their weapon's best range, dodge
rockets and grenades, and respawn. In any deathmatch game, from the console:

| Command | |
|---|---|
| `sv addbot [skin] [skill] [red\|blue]` | add a bot: a skin's name (`grunt`), any `model/skin`, or `random`; skill 0–5 or its name |
| `sv removebot <name\|all>` | remove one, or all |
| `sv listbots` | who is playing |
| `team [red\|blue]` | show or change your team in team deathmatch or CTF |

`bot_debug 1` prints each bot's goal, route and target once a second.

## Gore and physical blood

Blood droplets are **real, shaded sphere geometry**, not particles
(`cl_blood_spheres`). Q2RTX particles live in the effects TLAS, where a hit runs
a radial falloff and alpha-composites the result over the already-traced image —
no normal, no BRDF, no secondary ray. A particle therefore cannot be lit, cast a
shadow, or appear in a reflection at any price. These droplets go into the
**geometry** TLAS instead, as ordinary triangles with the full material path:
direct light, indirect bounce, shadows, and a presence in mirrors and water. All
droplets share one BLAS and one TLAS instance with positions baked in world
space, so a burst of sixty costs one instance, not sixty.

* **Simulation**: gravity, drag, speed, stretch, air lifetime, and collision
  against world geometry *and* models (`cl_blood_collision`,
  `cl_blood_model_collision`).
* **Landing and flow**: splats, streaks down walls, runs under gravity across
  sloped surfaces, edge detection so a run reaches a lip and drops off, pooling
  into puddles that grow and merge, draining, and flesh that behaves differently
  from stone (`cl_blood_flesh_cling`, `_damp`, `_run`; `_soak` lets blood caught in a
  pocket of a body, like the top of a medkit, soak in instead of circling).
* **Blood on bodies** (`cl_blood_skin`, on by default): a droplet that hits a
  monster, a corpse, an item or another player stains its skin where it
  touched, and a droplet running down the body leaves a trail. Gibs stay clean.
  The stain is painted into a small mask in the model's texture space, so it
  moves with the animation for free and a corpse keeps it. Splat size and soak
  are `cl_blood_skin_size` and `_strength`; the look is `pt_blood_skin_dark`,
  `_roughness` and `_specular`, and `pt_blood_skin_stats 1` prints the pool's
  use once a second.
* **Shading**: per-droplet light/dark variation, roughness and specular
  (`pt_blood_roughness`, `pt_blood_specular`), an animated surface ripple
  (`pt_blood_normal_*`, `pt_blood_wobble`), thin-film darkening
  (`pt_blood_thin_dark`, `_thin_power`), splat alpha and darkening, puddle sink.
* **Blood in water** (`cl_blood_water`, on by default): droplets that reach
  water spread out, sink and fade instead of bouncing off the surface. Lifetime,
  spread, sinking depth, wobble and a cap on how many dissolve at once are
  tunable (`cl_blood_water_life`, `_spread`, `_depth`, `_wobble`, `_max`).
* **Colour**: `cl_blood_color` forces one colour — red, green, blue, yellow,
  purple, or black/oil — while keeping the per-droplet shade variation, or leaves
  the game's own red/green as sent.
* **Cost controls**: `pt_blood_tess` (20 / 80 / 320 faces per droplet), distance
  LOD (`pt_blood_lod_near`, `_far`, `_air`), `cl_blood_max`, and
  `cl_blood_stats` / `pt_blood_stats`.
* **Droplets moved on the GPU** (`pt_blood_gpu_move`, default 1): a droplet
  that only slid since the last frame — running down a wall, say — keeps its
  mesh, and the GPU moves the copy it already holds instead of the CPU sending
  the whole mesh again. Blood in motion was tens of MB a frame over the bus;
  now it is 32 bytes a droplet. 0 sends them whole, as before.
* **Close-up droplets** (`pt_blood_lod_px`, default 1): a droplet in flight that
  is big on screen gets more triangles, up to 1280 or 5120, until its outline is
  within that many pixels of a circle. The largest droplets on screen get them
  first, from a fixed pool of 20 (4 × 5120 + 16 × 1280). Steps up inside a
  droplet's own slot are capped by `pt_blood_lod_budget` (extra triangles per
  frame), so the cost stays bounded however much blood is in the air.
* **Sound**: splatter and pooling sounds with their own distance, attenuation,
  spacing and thinning rules — because thinning landing sounds barely dents a
  busy fight, and the pooling rate is the knob that does.
* **Motion vectors** are per-vertex previous-position deltas packed into
  `custom0..2` and tracked client-side per droplet, which is what keeps bursts
  from leaving red comet trails under DLSS-RR.
* **`g_no_janitor`** (off by default) stops the entity janitor removing gibs and
  corpses, and the flies on corpses stay with them instead of leaving after a
  minute.

## Sound

* **Room reverb** (`s_reverb`, on by default): the rerelease's echo. The size of
  the space around the player and what it is made of (the footstep material
  words) pick a reverb preset from the rerelease's `sound/default.environments`,
  faded over `s_reverb_lerptime` milliseconds. `s_reverb_debug 1` prints what it
  picked. Menu and interface sounds stay dry, and so do radio voices (the
  marines' calls in base1, the pilots, the radio sets). It is part of Steam
  Audio's "spatial simulation": `s_steamaudio 0`, or no working `phonon.dll`,
  turns it off too, and the ray traced reflections take over from it while
  they are on.
* **Whole-level sounds** (`s_global_sounds`, 1 by default): sounds a map or
  monster plays at "no attenuation", heard at full level all over the level.
  Quake II put them in the player's head. At 1 the ones on something the
  player can be shown come from it: the flyby a ship sets off rides the ship,
  so base1's ships are heard going over, and a boss's scream comes from the
  boss. 2 places the map's invisible speakers too (explosions, battle sounds,
  alarms), from where each stands; 0 puts them all back in the head. Radio
  voices stay in the ear. Placed, they do not fade with distance; with Steam
  Audio, walls muffle them down to `s_global_floor` (0.25) at most, the low
  rumble getting through more than the treble, so a ship overhead is loud
  outside and a rumble through the building inside.
* **Steam Audio** (`s_steamaudio`, off by default): sounds in the world are mixed
  through Valve's Steam Audio instead of being placed by OpenAL. Each one goes
  through an HRTF, so direction comes across on headphones, and through a direct
  path filter fed by traces against the map and its moving brushes: a wall
  between the player and a sound muffles it by an amount that depends on the
  wall's material, and distance takes off treble. A sound round a corner comes
  round it, a little muffled, from the way it arrives (with `s_raytracing`, below). `s_steamaudio_hrtf 0` pans for
  speakers instead, `s_occlusion` (0-1) scales the muffling, `s_steamaudio_volume`
  trims the mix, and `sa_voices` lists every playing sound with its distance,
  gain and occlusion. The mix is held under `s_steamaudio_ceiling` (-3 dB under
  full scale; `s_steamaudio_limiter 0` turns it off), so a loud fight turns only
  the effects down rather than tripping OpenAL's limiter, which turns the
  music down with them; `sa_voices` prints how hot the mix ran.
  In the sound menu it is **spatial simulation**, shown only where
  `phonon.dll` runs (`s_steamaudio_available`, read-only); off, or without
  it, the sound is the stock game's. On, it gives the HRTF and the room
  reverb, and under it: **ray traced sound** (`s_raytracing`, on by default)
  switches the occlusion, reflections, pathing and diffraction on and off
  together - the separate cvars stay for the console, under it; **hardware**
  is `s_reflections_gpu`, offered only where the renderer can trace sound
  (`s_gpu_trace_available`, read-only; anywhere else it is the CPU). On the
  CPU there is no diffraction, and only the loudest `s_reflections_sources`
  get an echo of their own; **spatial output** is `s_steamaudio_hrtf`; then
  the room reverb's slider with ray traced sound off, or occlusion and the
  reflections' level with it on.
  With `s_reflections` (on by default) it also simulates
  sound off walls: rays from the player bounce round the map and its moving
  brushes (`s_reflections_bounces`, 64), every surface absorbing by its footstep
  material, and every sound gets the echo of where it is, while the player's
  own get the room's as heard from the player. `s_reflections_all 0` gives
  that to the loudest `s_reflections_sources` (8) only, and the room's to the
  rest; either way only sounds playing cost anything, and on the GPU a run
  shares its rays out among them. It takes over from the room reverb
  while it is on. `s_reflections_gain` scales it against the direct sound;
  `s_reflections_rays`, `s_reflections_rate` (runs a second) and
  `s_reflections_threads` trade it against CPU time, and `sa_voices` lists the
  slots too. With `s_reflections_gpu` (on by default) the rays are traced on
  the GPU's RT cores instead, up to `s_reflections_gpu_rays` (8192) a source,
  with everything after the tracing still Steam Audio's; it needs the RTX
  renderer on the ray query API (the default on NVIDIA), and falls back to the
  CPU wherever it cannot run. `sa_reflcheck` traces one run both ways from
  where the player stands and prints the two side by side. With `s_pathing`
  (on by default) sound also finds its way round
  the map: probes over every floor, `s_pathing_spacing` (3) metres apart, are
  baked into the shortest ways between them the first time a map is played
  (a second or so in the background, kept in `pathing/<map>.bin` under the game
  directory after that), and a sound behind a wall is heard along those ways,
  from the doorway or corner it comes round, by how far it travelled and how
  sharply it turned. A door that shuts closes the way through it;
  `s_pathing_alternates 1` then looks for another, at more CPU cost.
  `s_pathing_gain` scales it, and `s_pathing_rate` is runs a second (30). Where
  there is no probe in reach, the simpler corner search stands in. With
  `s_diffraction` (on by default) the GPU's RT cores work out instead how a
  hidden sound bends round the map's corners - every edge where two walls
  meet sticking out - by the theory of diffraction off a wedge: half its level
  just round a corner, less the harder it turns, and the treble far less than
  the bass, from the way it comes round. That takes the place of the probes'
  way wherever one corner gets the sound round; round two (a doorway, then
  along a corridor) the probes' way stands. `sa_voices` marks such sounds
  "e". It needs the RTX renderer on the ray query API, and `s_reflections_gpu`. It needs
  `phonon.dll` beside `q2rtx.exe`. Without it, or
  with `s_steamaudio 0`, OpenAL places everything as before. The release's
  phonon.dll is built from Steam Audio's source by `setup/build_phonon.py`,
  without Intel IPP; its licence (Apache 2.0) and notices are in
  `licenses/steam-audio/`.

## Authoring and debugging tools

* **[The light placement system](#the-light-placement-system)** — place, tune and
  delete real path-traced lights from inside the running game, saved to a per-map
  text file.
* **[The expanded material system](#the-material-system)** — roughness and
  metallic maps, RTX-Remix-style texture sidecars, per-material volumetric scale,
  DLSS guide-field overrides, MD5 scalar inheritance, and `mat which` /
  `mat reload`.
* **[The material painter](#painting-material-maps-mat-author)** (`mat author`)
  — paint a material's roughness, metallic, normal, emissive and height (POM)
  maps with a mouse brush, on the surfaces in photo mode or on a flat view of the map, and
  save them back to the texture files and the `.mat` entry.
* **[`mapcvar`](#per-map-settings-mapcvar)** — set a cvar for the current map
  only, restoring the *player's* value afterwards rather than the compiled-in
  default.
* **`whereis <file>`** and **`path`** to see which archive or directory a file
  actually came from.
* **`whatisit [substring]`** — names whatever you are looking at: the model it
  was given (by name), its skin index, frame, effects and renderfx. It is a
  *client* command, so it works during demo playback where there is no game
  library to ask, and it aims with the render view, so it follows the photo-mode
  free camera. Two models that are reskins of each other cannot be told apart in
  a screenshot and are obvious here. With a substring it skips aiming and lists
  every entity in the frame whose model name matches, which is how to catch
  something that is only on screen for a moment. When a game is running it also
  forwards to the game library's `whatisit`, which adds the classname, `style`,
  health and spawnflags.
* **`spawnmonster <classname> [distance]`**, **`firetarget <targetname>`**,
  **`killmonsters [radius]`** and **`setpos x y z [pitch yaw]`** — cheat-gated,
  for reaching behaviour that otherwise sits behind a level's worth of map.
* `pt_sun_vis_feedback`, `vid_present_stats`, `vid_swapchain_images`,
  `vid_vsync_mailbox`, `vid_fullscreen_exclusive`, plus Vulkan validation helpers
  (`vk_gpu_av`, `vk_gpu_diag`, `vk_sync_validation`, `vk_shader_printf`), and on
  Direct3D 12 `d3d12_info` and `d3d12_show <image>` (any G-buffer image on
  screen).

## CPU path tracer benchmark

`cpu_bench` takes the frame on screen and path traces it again on the CPU alone,
as a Cinebench-style benchmark. The screen is cut into tiles, handed out from
the centre outwards. Every thread takes the next tile as soon as it finishes
one, and a bracket marks each tile being worked on. On a hybrid Intel CPU the
bracket's colour shows which kind of core has the tile, orange for a P-core and
blue for an E-core, and the result says what share of the work each kind did.
When the last tile lands, the panel in the top left shows the time and the
samples and rays per second, and the same numbers go to the console.

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/quake035.jpg)

*Part way through a run on an i9-12900K (8 P-cores + 8 E-cores, 24 threads):
native resolution, 256 spp, 8 bounces, fog on.*

* **`cpu_bench`** starts a run, or stops the one on screen and goes back to the
  game. **`cpu_bench 1`** always starts a fresh run and **`cpu_bench 0`** always
  stops. The number is not a thread count; that is `cpu_bench_threads`. A map
  change also ends a run, and the game keeps running underneath while it
  renders.
* **What it renders** is the scene the GPU renderer already holds: the world and
  brush models, the posed models, the textures with their normal, roughness,
  metallic and emissive maps, the map's light polygons, the sun and the selected
  sky. The physical sky only exists on the GPU, so its cube is copied back when
  the run starts.
* **How it renders**: each bounce takes one sun ray and one light sample (picked
  by RIS from the cluster's light list), then a Lambert + GGX bounce. There is no
  ReSTIR, no SHaRC and no denoiser. It is a reference renderer, so the picture
  converges on the answer rather than on what the real-time frame looks like.
* **Fog** follows the [photo mode](#photo-mode) fog: the same medium, `cl_fog`
  and the map's fog settings, and the `pt_fog_*` brightness knobs. That covers
  sun shafts with their shadows, light from the map's lights (lava included) and
  sky light. As on the GPU, fog lies only along the camera ray and through glass
  and mirrors, stops at water surfaces, and is absent when the camera is
  underwater. It costs roughly 30% of the speed, so compare runs with fog on or
  off, not one against the other.
* **Infinite mode** (`cpu_bench_infinite 1`): once every tile has
  `cpu_bench_spp` samples, another round starts on top, and the picture keeps
  cleaning up until you stop it. Each round's time is printed to the console
  (`cpu_bench: 128 spp in 56.3 s: ...`) and shown on screen, along with the total
  spp so far and how far the next round has got.
* **Not drawn**: dynamic and model lights (muzzle flashes, rockets, blaster
  bolts), particles, sprites, beams, explosions, the player model, shells, and
  animated or scrolling materials.

| cvar | Default | Notes |
|---|---|---|
| `cpu_bench_spp` | `64` | Samples per pixel. In infinite mode, samples per round. |
| `cpu_bench_scale` | `0.5` | Render resolution as a fraction of the window, `0.05` to `2`. `1` is native. |
| `cpu_bench_bounces` | `2` | Indirect bounces, `0` to `8`. |
| `cpu_bench_threads` | `0` | Worker threads. `0` uses every logical processor. |
| `cpu_bench_tile` | `64` | Tile size in pixels, `8` to `512`. |
| `cpu_bench_progressive` | `0` | `1` gives every tile one sample per pass instead of finishing each tile in one go, so the whole picture appears at once and then cleans up. |
| `cpu_bench_clamp` | `64` | Firefly clamp. An indirect sample brighter than this many times the scene's auto-exposure level is clipped. `0` turns it off. |
| `cpu_bench_fog` | `1` | Fog, when `cl_fog` and the map have it. |
| `cpu_bench_infinite` | `0` | Keep adding rounds of `cpu_bench_spp` until stopped. |

All of them are saved to the config. The score depends on the view, the map and
every setting above, so compare runs made from the same spot with the same
settings. RTX renderers only (Vulkan and Direct3D 12).

## Direct3D 12 renderer

`vid_rtx 3` is a second path tracer, on Direct3D 12 and DXR, alongside the
Vulkan one (`vid_rtx 1`). It is the same renderer on another API, not a port:

* **One shader source.** Every shader is the Vulkan GLSL, compiled a second time
  and translated to DXIL at build time (`spv2dxil`: SPIRV-Cross, then DXC).
  Nothing in `baseq2/shader_d3d12` is written by hand.
* **One frontend.** The CPU half — the scene, models, materials, lights, fog,
  blood, the DLSS settings — is the Vulkan renderer's own code, called rather
  than copied. Only the API layer is new.

So `vid_rtx 1` against `vid_rtx 3` compares the two APIs on the same frame. On
the developer's RTX 5070 Ti the Direct3D 12 renderer has run noticeably faster,
around 20%.

What it runs:

* The whole path tracer: the bounces, glass and water, the physical sky, ReSTIR,
  the radiance cache (SHaRC), the volumetric fog, blood, NVIDIA Flow fire and
  smoke, ray-traced sound, photo mode and dynamic resolution, and the post
  effects (bloom, motion blur, chromatic aberration, film grain, the CRT filter).
* DLSS Super Resolution, Ray Reconstruction and Frame Generation through NGX's
  Direct3D 12 entry points, again with no Streamline. Reflex goes through NVAPI
  (`nvapi64.dll`, which the NVIDIA driver installs). HDR output (`vid_hdr`) is
  scRGB, as on Vulkan. On Vulkan, when the driver offers no scRGB swapchain,
  HDR goes out as HDR10 instead (`vid_hdr_format`: `0` scRGB if offered, else
  HDR10; `1` scRGB only; `2` HDR10 first).
* The same cvars and the same menus, the Player Setup model view, the profiler
  (`profiler 1`), `vid_present_stats`, `cpu_bench` and the debug views.

Its own options, under the renderer page while it is selected:

| cvar | Default | Notes |
|---|---|---|
| `d3d12_frame_latency` | `2` | Finished frames that may wait for the display: `1` least input lag, `3` steadiest pacing. Restarts the renderer. |
| `pt_ser` | `0` | Shader Execution Reordering, on shader model 6.9 GPUs: `1` on, `2` ray generation only. An A/B, not saved; measured here it costs about 1 ms. |

`pt_ptlas` (partitioned TLAS) and `pt_clusters` (clustered geometry), from RTX
Mega Geometry, are A/B switches, shown only where the driver supports them. Both
default to off, and clustered geometry measured slower here. Clustered geometry is
on both RTX renderers; the partitioned TLAS is Direct3D 12 only, since the Vulkan
version crashed the NVIDIA driver (issue #27) and is switched off.

Not on Direct3D 12: multi-GPU, `ray_tracing_api` (it always uses ray queries),
`pt_async_compute` (off by default on Vulkan too) and `reload_shader`.

**Requirements:** Windows 10 or 11, 64-bit, and a GPU with feature level 12_0 and
DXR 1.1 inline ray tracing. DirectX 12 Ultimate is not required: features beyond
the base path are used only where the GPU reports them, and `d3d12_info` prints
what it reports. The Agility SDK runtime runs from `D3D12\` next to the
executable. If the renderer cannot start, the game says so and falls back to
Vulkan.

In the menu: **options** → **graphics settings** → **renderer...** →
**renderer**: *rtx (direct3d 12)*, shown when the build has it. Or `vid_rtx 3`
in the console.

**The DLL Windows 10 needs.** The release package and the Actions builds
include the renderer and its shaders, and Windows 11 runs it on its own D3D12
runtime. Windows 10's runtime is too old, so it also needs Microsoft's Agility
SDK runtime. That is closed source and is not shipped with this GPL program,
the same as the DLSS DLLs. Download version 1.620.1 of the
[Microsoft.Direct3D.D3D12](https://www.nuget.org/packages/Microsoft.Direct3D.D3D12/1.620.1)
package, rename the `.nupkg` to `.zip`, and copy `build/native/bin/x64/D3D12Core.dll`
out of it into a `D3D12\` folder next to `q2rtx.exe`. It has to be 1.620.1,
the version the game is built against. `README-FIRST.txt` in the package says
the same. To build the renderer yourself, see step 5 of the
[build instructions](#build-instructions). How it is put together, and what is
left, is in [src/refresh/d3d12/ROADMAP.md](src/refresh/d3d12/ROADMAP.md).

## Software renderer

`vid_rtx 2` is id's original span renderer, the one Quake II shipped with in
1997 (by way of Q2PRO), drawing everything on the CPU. It starts out looking
like the original and is brought up to date to run on today's CPUs at today's
resolutions, native 4K included. It plays the classic game and the remaster's
maps.

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/quake025.jpg)

*8-bit: the original 256-colour palette and lighting.*

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/quake026.jpg)

*32-bit: every colour, and coloured light.*

* **Colour** (`sw_8bit`): 8-bit is the original look. Textures are reduced to
  Quake II's palette, light goes through its lighting table (`colormap.pcx`),
  dynamic lights are white, and Rogue's IR goggles work as they did. 32-bit
  keeps every colour of the textures and the coloured light of the maps.
* **Internal resolution** (`sw_scale`): draws the 3D view at a half, a third,
  a quarter, a sixth or an eighth of the window and scales it up with nearest
  neighbour, for the chunky original look and a lot of speed.
* **Threads** (`sw_threads`): the world's surfaces and spans, large
  translucent surfaces, fog and the upscale are shared across every CPU
  thread. Walking the BSP, sorting the edges, models and particles stay on
  one. `1` draws on one thread, as the original did.
* **The remaster's maps**: their finer lightmaps are resampled onto the
  original 16-texel grid, edges shared by more than two faces are drawn
  correctly, and alpha-tested foliage and grates are see-through.
* **Extras for 32-bit, off by default**, since the original had neither:
  `sw_fog` is the remaster's fog, by distance and in height bands, computed
  the way the remaster computes it from the map's own values, `trigger_fog`
  fades included. `sw_glowmaps` uses the remaster's glow maps, so lights and
  screens stay lit in the dark.

| cvar | Default | Notes |
|---|---|---|
| `sw_8bit` | `1` | `1` 8-bit (original), `0` 32-bit. |
| `sw_scale` | `1` | `1` native, `2`, `3`, `4`, `6` or `8` for a fraction of the window. |
| `sw_threads` | `0` | `0` every logical processor, `1` the original single thread, or a count. |
| `sw_dynamic` | `1` | Rockets, muzzle flashes and other moving lights. |
| `sw_waterwarp` | `1` | The wobble when your head is under water. |
| `sw_polyblend` | `1` | The full-screen tint for damage, pickups and liquids. |
| `sw_fog` | `0` | The remaster's fog. 32-bit only. |
| `sw_glowmaps` | `0` | The remaster's glow maps. 32-bit only. |

`r_speeds 1` prints how long each stage of the view took, and on how many
threads. The software renderer always loads the classic `.wal` and `.pcx`
textures, and none of the path tracer's effects apply: blood is plain
particles, and there is no simulated fire, motion blur, CRT filter or film
grain.

In the menu: **options** → **graphics settings** → **renderer...** →
**renderer**: *software*, with its settings underneath.

## Inherited from Quake II RTX

Everything the original project shipped still works: cutting-edge denoising,
cylindrical projection, dynamic "time of day" lighting, caustics and coloured
light through tinted glass, physically based materials, recursive reflections and
refractions on water, glass, mirror and screen surfaces, procedural environments,
sunlight with direct and indirect illumination, volumetric god rays, the player
avatar casting shadows and appearing in reflections, multi-GPU (SLI), deathmatch
and cooperative multiplayer, optional two-bounce indirect illumination,
high-quality screenshot mode, and the [photo mode](#photo-mode). Fixes made in
the upstream Quake II RTX repository after this fork was created have been
merged in.

---

## Playing the rerelease campaign

The rerelease content is loaded from the `rerelease` game directory, and you no
longer have to unpack anything to get it there. Copy the whole `rerelease` folder
out of your *Quake II* (2023 rerelease) install and merge it into this one, so it
sits alongside `baseq2`:

```
Q2RTX/
  baseq2/            <- original Quake II pak files, as usual
  rerelease/         <- copied from <Quake II install>/rerelease
    Q2Game.kpf         (localisation, read straight from the archive)
    baseq2/
      pak0.pak         (all rerelease maps, models, textures and sounds)
      music/
      video/
```

On Steam the source folder is `steamapps/common/Quake 2/rerelease`; the `.exe`
and `.dll` files it contains are ignored and can be left in place or deleted.

Then launch Q2RTX as usual. When it finds the rerelease's data in `rerelease`, it
starts in that game directory with no `+set game rerelease` needed, and
**Single player → quake ii** lists both games: **quake ii original**, then
**quake ii rerelease** and the rerelease's expansions and *Quake II 64*. Picking
the original game switches to `baseq2` before it starts and keeps your
settings: both games use `rerelease/q2config.cfg`, and `baseq2/q2config.cfg` is
left alone. `+set game baseq2` (or `+game baseq2`) still starts in the original
game, with its own config.

Unpacking `pak0.pak` by hand still works exactly as before, and loose files
always take priority over the archives, so anything this project ships in
`rerelease/overrides`, `rerelease/materials`, `rerelease/textures` or
`rerelease/models` continues to override the shipped data either way. Run `path`
in the console to see the resulting search order, and `whereis <file>` to check
which archive or directory a given file came from.

---

# The Light Placement System

A level-design tool rather than a game feature, implemented in
[`src/client/lightedit.c`](src/client/lightedit.c).

The rerelease's own lighting is the `dynamic_light` entities baked into each BSP.
The lights this system places are the same kind of thing — an analytic light
handed to the path tracer — but placed by hand from the console and kept in a
per-map text file instead of in the map. **That is the whole point:** a light can
be placed, judged, retuned and deleted while you are looking at the room it
lights, with no map compile in between.

These lights are deliberately **not** gated by `cl_dynamic_lights`. That cvar
exists to switch the map's own lighting on for comparison, and a hand-placed
light has to stay lit while exactly that comparison is being made. `light_enable`
is their own switch.

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/quake048.jpg)

*Tuning a placed light on mgu6m1: `light debug_on` draws it as a sphere,
`light print` reads it back and `light edit brightness 2` retunes it.*

## Quick start

```
light debug_on            // draw every light as a sphere you can aim at
light place 255 200 150 200 24 5
                          // warm light, brightness 200, 24-unit emitter, vol 5
light edit brightness 150  // aim at it and retune, one attribute at a time
light print                // read back everything about it
light delete               // aim at it and remove it
```

Every change rewrites `<gamedir>/maps/lights/<mapname>.cfg` immediately, so there
is no save step and nothing to lose on a crash. `light reload` re-reads that file
from disk.

## Commands

| Command | Meaning |
|---|---|
| `light place <r> <g> <b> <brightness> [radius] [volscale]` | put a new light in front of the camera |
| `light replace [<r> <g> <b> <brightness> [radius] [volscale]]` | put a new light in front of the camera that **stands in for** the map light under the crosshair; anything not typed is inherited from that entity |
| `light edit <attribute> <value>` | change one attribute of the light under the crosshair |
| `light edit <r> <g> <b> <brightness> [radius] [volscale]` | the older all-at-once form, still works |
| `light vol <scale \| default>` | shorthand for `light edit vol` |
| `light print` | the light under the crosshair in full, or the whole list |
| `light styles` | enumerate the lightstyles this map has |
| `light delete` | remove the light under the crosshair |
| `light debug_on` / `light debug_off` | show the lights as spheres |
| `light reload` | re-read the file from disk |

`debug_on` and `debug_off` are the only subcommands that mean anything without a
map loaded.

## Attributes

`r`, `g` and `b` are **0..255, as typed**. `brightness` is on the same 0..255
scale but takes **fractions**, so a large, barely-there light can be
`brightness .1` or `.05` — at a small radius even `1` is quite bright. `radius` is in world
units and is the size of the emitter sphere, which is what softens the shadow
edge; it also sets the size of the debug marker and of the crosshair pick target,
so what you see in debug mode is exactly what you pick.

`light edit` takes one attribute at a time, so nothing has to be retyped to
change one number:

| Attribute | Value | Aliases |
|---|---|---|
| `rgb` | `<r> <g> <b>`, 0..255 each | `color`, `colour` |
| `red` / `green` / `blue` | one channel of the colour | |
| `brightness` | 0..255, fractions allowed (`.5`, `.1`) | `bright` |
| `radius` | emitter size in world units | `size` |
| `vol` | volumetric scale | `volume`, `volscale` |
| `cone` | spot cone as a **full** angle in degrees, or `off` for a point light | `angle` |
| `style` | lightstyle index; `0` is steady — see `light styles` | `lightstyle` |
| `aim` | point it where the camera is looking | `direction` |
| `origin` | move it to in front of the camera | `move` |
| `x` / `y` / `z` | nudge one coordinate | |

Every **inheritable** attribute also takes `default`, which unstates it and sends
it back where it came from: the entity for a replacement light, or the plain
default for a placed one. `origin`, `x`, `y` and `z` are the light's own and have
no default. Setting one colour channel of an inherited colour materialises the
other two from the entity first, so `light edit red 255` means what it looks
like.

Every light has all of these — a hand-placed light can be given a cone and a
lightstyle too — and a light that has never been given one behaves exactly as it
always did: a steady point light.

## Volumetric scale: how much fog a light makes

`volscale` is RTX Remix's per-light `volumetricRadianceScale`: how much a light
scatters into the fog **relative to** how much it lights surfaces.

* `1` — the same as its surface lighting
* `0` — lights the room but makes no fog at all
* above `1` — a light that is mostly there for its beam

Omitting it, or `light vol default`, leaves the light on its **class default**,
and that is what the file stores: the column is only written for lights that were
actually given one, so raising the class cvar still moves every light that never
had an opinion.

Nothing in *Quake II*'s data carries such a number, so the resolution order is:

1. the light's **own** value, if it has one (`light place … <volscale>`, a
   `dynamic_light` entity's `volumetric_scale` key)
2. `pt_fog_scale_sky` for **sky brushes** — the fog counts these through its own
   sky term with its own visibility trace, which is why that default is `0`
3. the **material's** `volumetric_scale`, if the surface has one
4. the **class default**:

| Class | cvar | Default | What is in it |
|---|---|---|---|
| dynamic | `pt_fog_scale_dynamic` | `0.2` | every `dlight_t`: weapon fire and muzzle flashes, `misc_flare`, `target_light`, the flashlight, the rerelease `dynamic_light` entities, and the lights placed with `light place` |
| emissive | `pt_fog_scale_emissive` | `0.2` | every triangle of a BSP or model face whose material is `is_light` — with `cl_dynamic_lights 0`, nearly all of a map's lighting |
| model | `pt_fog_scale_model` | `0.2` | emissive surfaces on md2/md5 models, and beam and laser cylinder lights |
| sky | `pt_fog_scale_sky` | `0.0` | sky brushes |

All four are plain (non-archived) cvars, so changing one really does change
behaviour for an existing install.

## Standing in for the map's own lights

The rerelease's `dynamic_light` entities no longer light anything themselves.
They are **dormant**: with debug on they draw as **black** spheres marking a
position, and `light print` on one dumps everything the entity says.

`light replace` then builds a real light that stands in for it — the entity stops
emitting for good and the new light is drawn instead. The replacement is a
**normal light in its own right**, placed in front of the camera rather than at
the entity, so its position is yours to choose. What it takes from the entity is
every attribute you did not type: colour, brightness, cone, lightstyle, aim — and
its **switchability**, so a light the game turns on and off goes on doing that.
Anything the entity does not specify falls back to the ordinary default, which is
what happens with the volumetric scale.

A replaced entity keeps a half-size black marker while debug is on, so a glance
at a room says which map lights have been dealt with. Deleting the replacement
puts the entity back to dormant.

Only debug mode makes a dormant map light pickable — with the markers off there is
nothing on screen to aim at.

When you have placed lights right on top of dormant ones, the black disc hides
yours and can win the pick. `light_dormant_markers 0` hides the map lights'
markers and takes them out of picking, so the crosshair only ever selects your own
lights. Set it back to `1` to `light replace` a map light.

A **Quake 1** map's lights are map lights the same way: its shadow-casting
`dynamiclight` entities and every light its compiler baked in (`light`,
`light_fluoro`, `light_globe`, the torches, `light_candle`...). A replacement
takes the entity's colour and its brightness from Quake's `light` value (300 is
about 3.6 on the editor's scale), and a light the game switches keeps switching
through its style. `cl_dynamic_lights 1` lets the unreplaced ones light the map,
to compare. `light_q1_entities 1` brings back the old behaviour: on a map with no
light file, its lights are copied into the editor as placed lights.

## The file

`<gamedir>/maps/lights/<mapname>.cfg`, rewritten in full after every change. It
is read back through the normal search path, so a finished set can be packed into
a `.pkz` and shipped.

```
// placed lights for mgu1m1 - written by "light place"
// x y z   r g b   brightness   radius   [volumetric scale]   [cone d] [style n] [aim x y z]

// lights that STAND IN for the map's own dynamic_light
// entities, which stop emitting. The first origin is the
// ENTITY's, and is the link; the second is this light's own.
// Attributes not listed are inherited from the entity.
// maplight <entity x y z>  <x y z>  [rgb r g b] [bright n] [radius r] [vol v] [cone d] [style n] [aim x y z]
maplight 1072.0 2200.0 -32.0   1071.9 2190.7 -30.9  radius 4.0  vol 5.000
```

A replacement is linked to its entity by the **entity's origin**, stored as its
own column: that is the one identity these entities have, it is readable, and it
survives a recompile as long as the light has not moved. The replacement's own
origin is separate, because it is allowed to be somewhere else entirely.

## cvars

| cvar | Default | Meaning |
|---|---|---|
| `light_enable` | `1` | master switch for hand-placed lights; independent of `cl_dynamic_lights` |
| `light_scale` | `2000` | maps `brightness 255` onto engine light units. The map's own lights come out around 128..2048, so full brightness here is comparable to a bright one of those |
| `light_place_dist` | `64` | how far in front of the eye a new light goes when nothing is in the way |
| `light_pick_size` | `8` | floor on the crosshair pick radius, so a small light is still hittable from across a room |
| `light_debug_brightness` | `1` | brightness of the debug markers. They are emissive particles, so this is the knob for stopping them washing out the room you are judging |
| `light_marker_opacity` | `4` | how solid the map lights' black markers read. This is an alpha but is deliberately allowed **above 1**: a radial falloff is applied and then clamped, so `1` is a soft translucent blob and `4` is a solid disc with a soft rim |
| `light_dormant_markers` | `1` | `0` hides the map lights' black markers (dormant and replaced) and makes them unpickable, so a light you placed on top of one is the one the crosshair selects. Your own lights stay drawn. `toggle light_dormant_markers` flips it |

The renderer's whole frame budget is `MAX_DLIGHTS` (256), shared with the map's
own `dynamic_light`s, so at most 256 hand-placed lights are kept per map.

---

# The Material System

The engine defines surface properties — textures, material kinds, flags — in
`*.mat` files. Overdrive keeps the original format and load order and extends it
in several directions.

## Files and load order

1. Every `materials/*.mat` in the game directory (or **directories**, when
   playing a non-base game) is read in alphabetical order, and later files
   override earlier ones.
2. Then `<mapname>.mat` is read when a map loads. Its materials override the
   global ones — but only for **map geometry**, not models.

Loose files always beat archives, so `rerelease/materials/*.mat` shipped by this
project overrides whatever the remaster's `pak0.pak` contains.

An entry can define several materials at once:

```
textures/e1u2/wslt1_5,
textures/e1u2/wslt1_6:
    texture_base overrides/*.tga
    texture_normals overrides/*_n.tga
    texture_emissive overrides/*_light.tga
    is_light 1
```

The `*` in a texture path is replaced with the material's base name, so either
`wslt1_5` or `wslt1_6` above.

## Attributes

Attributes marked **(new)** do not exist in upstream Quake II RTX.

| Attribute | Type | Meaning |
|---|---|---|
| `texture_base` | path | albedo |
| `texture_normals` | path | normal map |
| `texture_emissive` | path | emissive map |
| `texture_mask` | path | alpha / cutout mask |
| `texture_roughness` | path | **(new)** roughness map. Linear data, never sRGB |
| `texture_metallic` | path | **(new)** metallic map. Linear data, never sRGB |
| `texture_height` | path | **(new)** height map for parallax occlusion mapping. Greyscale, white raised, black sunken; red channel read |
| `texture_stained_mask` | path | **(new)** for a stained glass material (`stained_glass 1`, `kind STAINEDGLASS`): which texels are glass (white) and which are an ordinary surface round it (black), cut at 50%; red channel read. Without one, every texel is glass. Black texels get the material's normal shading with no glow, and only white ones let the window light through. Painted with `mat author`'s **glass** map. Not auto-discovered: name it in the `.mat` |
| `displace_in` | float | **(new)** how far black in the height map sinks below the surface, in texture-repeat units (`0.05` = 5% of one tile). Default `0.05`, as in RTX Remix |
| `displace_out` | float | **(new)** how far white rises above the surface, same units. Default `0` |
| `displace_clamp` | bool | **(new)** the texture is drawn once on its face, not tiled: parallax occlusion treats everything outside the tile the hit lands in as flat and never samples the next copy. Default `0` |
| `kind` | name | `REGULAR`, `CHROME`, `GLASS`, `WATER`, `SLIME`, `LAVA`, `SKY`, `INVISIBLE`, `SCREEN`, `CAMERA`, and — newly namable from a `.mat` — `TRANSPARENT`, `TRANSP_MODEL`, `CHROME_MODEL`, `STAINEDGLASS` (see [Stained glass](#stained-glass)), and `BLOOD`: a pool of thick liquid, opaque in its texture's colour, with slow waves and a wet shine (`bump_scale` = the waves' height, `roughness_override` = how dull it is, 0.08 unless stated) |
| `stained_glass` | bool | **(new)** the texture is thick coloured glass with a light behind it, which comes into the room in its colours. `kind STAINEDGLASS` sets it, with `is_light 1`. Its own settings are in [Stained glass](#stained-glass) |
| `is_light` | bool | this surface emits |
| `light_styles` | int | 0 = no light style, 1 = the face's own (default), 2-63 = that light style on every face of the material, glow and light (`mat light_styles 10` = fluorescent flicker) |
| `bsp_radiance` | bool | take radiance from the BSP lightmap |
| `default_radiance` | float | radiance when `SURF_LIGHT` is absent |
| `synth_emissive` | bool | generate an emissive texture from the base texture |
| `emissive_threshold` | int | threshold for that synthesis |
| `emissive_factor` | float | scales the emissive |
| `base_factor` | float | scales the albedo |
| `bump_scale` | float | normal-map strength |
| `roughness_override` | float | forces roughness |
| `metalness_factor` | float | scales the sampled metallic |
| `specular_factor` | float | scales the specular lobe |
| `rough_scale`, `metal_scale`, `emissive_scale` | 1..4 | **(new)** draws the roughness, metallic or emissive map that many times its size, with nearest-neighbour upscaling, so with texture filtering on its texels stay crisp up close instead of blending into the next one. Meant for low-resolution maps (Quake 1's 64 x 64) that should look the way `pt_nearest 1` shows them, without point-sampling the whole game. The file, and what `mat author` paints, stay at their own size. A map that several materials share is drawn at the largest scale any of them asks for, and no side goes past 4096 texels. A Quake III stage's own roughness and metallic maps follow `rough_scale` and `metal_scale`. Live: `mat rough_scale 2` takes effect on the next frame. Also on the `mat author` panel's **upscale** slider. `1` (the default) draws the map as loaded |
| `volumetric_scale` | float | **(new)** how much every surface using this material scatters into the fog, relative to how much it lights the room. Negative (the default) means "not stated", and the class default applies — see [Volumetric scale](#volumetric-scale-how-much-fog-a-light-makes) |
| `curved_water` | bool | **(new)** says this `WATER` / `SLIME` surface is a **closed shape** rather than a flat brush face, so *all* of it takes the force-field (glass) path rather than only the part whose normals face sideways. That is both uniform and the only way a water surface shows its own texture |
| `dlss_guide_field` | 0..3 | **(new)** overrides `pt_dlss_guide_field` for surfaces using this material. Only consulted where the renderer splits a pixel into a reflection and a refraction field — glass, water, slime, chrome — and ignored everywhere else. Same numbering as the cvar, so whichever value looked right in the console is the value to write here |
| `albedo_strength` | float | **(new)** overrides `pt_bounce_albedo_power` (the Video menu's "bounce light strength" slider) for surfaces using this material: the power its albedo is raised to when it passes light on to the next bounce. Same numbers as the slider — `1` is physical, lower bounces more — and it **replaces** the slider rather than scaling it. Only the bounced light changes, never how the surface looks. `0` or negative (the default) means "not stated", and the slider decides. `pt_bounce_albedo_material 0` ignores every material's value, for an A/B comparison; `mat reload` picks up edits |

## Automatic texture discovery

When a material is not defined for a surface — or when a definition only tunes
scalars and does not name a `texture_base` — the engine fills the empty slots
from files sitting next to the base texture. It looks in `overrides/` first, then
in the original texture path:

| Suffix | Slot | Notes |
|---|---|---|
| `_n.tga` | normals | |
| `_rough.tga` | roughness | **(new)** RTX-Remix-style sidecar — no `.mat` entry needed |
| `_metallic.tga` | metallic | **(new)** RTX-Remix-style sidecar |
| `_height.tga` | height | **(new)** height map for parallax occlusion mapping, with the default `displace_in 0.05` |
| `_light.tga` | emissive | |
| `_glow.png` | emissive | **(new)** the rerelease's own name for an emissive map, and it ships one beside nearly every MD5 skin. Accepted **only under `md5/`** — 1571 `_glow.png` files exist across `rerelease/` and `baseq2/` and only 143 are under `md5/`; accepting the suffix everywhere would silently turn hundreds of ordinary wall textures into light sources and relight every map. A `_glow` map masks with alpha, so the alpha is folded into RGB on load |

A slot is only ever auto-filled when the definition did not state it — so an
explicit `texture_normals`, **and an explicit `texture_normals 0`** meaning "this
material has none", wins over whatever happens to be lying beside the texture.

If there is no normal map and no metallic map the material is assumed to be a
plain diffuse one and `specular_factor` / `metalness_factor` are zeroed — unless
the definition asked for those itself.

### Automatic emissive synthesis

With `pt_enable_surface_lights` nonzero, wall surfaces flagged `SURF_LIGHT` (but
not `SURF_SKY` or `SURF_NODRAW`) generate an emissive texture from the base
texture and `pt_surface_lights_threshold`, and are marked `is_light`. For a
material you have defined yourself, use `synth_emissive` and
`emissive_threshold` to ask for this explicitly.

## MD5 scalar inheritance

The rerelease's MD5 models are **re-unwrapped**. Measured across seven models,
the MD5 and MD2 texture coordinates for the same surface point disagree by about
0.6 of the UV range — the same as two unrelated layouts — so none of Q2RTX's
hand-authored PBR *textures* can be reused.

What survives a re-unwrap is everything that is not a texture lookup: how bright
the base is, how rough the surface is, how much the emissive counts. So when an
MD5 skin is loaded, the classic `.md2` skin's material is found and its
**layout-independent tuning** is copied across: `bump_scale`, `emissive_factor`,
`base_factor`, `light_styles`, `bsp_radiance`, `default_radiance`,
`emissive_threshold`, `volumetric_scale`, `dlss_guide_field`, the material
**kind**, and the `curved_water` bit. Textures, and anything that names one, are
deliberately not copied.

Without this an MD5 model renders at `base_factor 1.0` against the classic
model's 1.5–2.5 — visibly darker than the MD2 it replaces.

Two important exceptions:

* Anything the MD5 skin's **own** definition states wins. Writing
  `specular_factor 3` against an md5 skin is a deliberate statement about that
  skin.
* `roughness_override` and `specular_factor` are **not** inherited when the MD5
  skin brought its **own** `_rough.tga` sidecar, and `metalness_factor` is not
  inherited when it brought its own `_metallic.tga`. Every one of the 140 `.mat`
  entries carrying `roughness_override 1` pairs it with `specular_factor 0`, and
  it means "this MD2 has no roughness map, render it fully diffuse". Inheriting
  that onto an MD5 that *does* have a baked roughness map pinned roughness to 1
  and zeroed the specular lobe, silently discarding all 55 baked MD5 roughness
  maps in the tree — the image loaded, bound, sampled, and the result was thrown
  away.

## Stained glass

`kind STAINEDGLASS` turns a texture into a pane of thick coloured glass with a
light behind it, a lamp or the sun, and lets that light into the room. It was
made for Quake's windows (the one behind the ogre in the
[Quake screenshot](#quake-support)), which are only a picture on a solid wall.
Nothing behind the wall is ever traced: the surface stays opaque, and the light
behind it is described by a few lines in the `.mat`.

* **The glass** glows with the light coming through it, the lead between the
  pieces stays dark, and where the eye, the glass and the light line up, the
  light itself shows through. The normal map bends the light's way through, and
  the colour deepens when the glass is seen at a slant.
* **The room** gets the light in the glass's colours, in two parts. The light
  that goes straight through throws a sharp image of the window onto the floor
  and walls, sharper the smaller the light. The light the glass spreads becomes
  a soft glow in the window's average colour. Both light the
  [volumetric fog](#volumetric-fog-and-atmosphere) too, so the shafts through a
  window take its colours.

One texture tile is one window, with its light behind the middle of the tile.
A window on a door or another moving brush gives only the soft glow. The shader
code is only built into the path tracer while a map has stained glass, so other
maps don't pay for it.

`kind STAINEDGLASS` is `kind REGULAR` with `stained_glass 1` and `is_light 1`.
The base texture is the glass's colour (what it lets through), and the
`texture_emissive` is not used. These set the light:

| Attribute | Default | Meaning |
|---|---|---|
| `emissive_factor` | `1` | how bright the light behind the glass is. With `stained_scatter 1`, the glass glows as bright as an ordinary emissive texture with the same factor |
| `light_factor` | `1` | scales the light cast into the room only, not how bright the glass looks |
| `stained_light_height` | `0.5` | where the light sits up the tile: `1` is level with the top of the picture, `0` its bottom |
| `stained_light_distance` | `1` | how far behind the glass, in tile heights |
| `stained_light_sun` | `0` | `1` makes it a sun: parallel light, from where the lamp would be as seen from the middle of the tile. A lamp lights the glass less towards its edges; a sun lights it evenly |
| `stained_light_size` | `2` | the light's radius in degrees, seen from the middle of the tile: how soft the window's image is. The sun is `0.27` |
| `stained_scatter` | `0.6` | how much of the light the glass spreads, like old hand-made glass. `0` is clear: all of it goes straight through, for a sharp image and the light seen as a spot. `1` spreads it all, into the soft glow only |
| `stained_spread` | `25` | how wide the bright bloom round the light's way through the glass is, in degrees |
| `texture_stained_mask` | | which texels are glass (white) and which are the frame or wall round it (black). See [Attributes](#attributes) |

Quake's `window01_2`, `window01_3` and `window02_1` are stained glass in
`id1/materials/quake1.mat`:

```
textures/q1/window02_1:
	kind STAINEDGLASS
	texture_base materialDev/remix/TextureDev/window02_1.png
	texture_normals materialDev/remix/TextureDev/window02_1_normal.png
	metalness_factor 0
	emissive_factor 0.5
	light_factor 4
	stained_light_height 1
	stained_light_distance 1
	stained_light_sun 1
	stained_light_size 2
	stained_scatter 0.6
	stained_spread 25
```

`mat print` on a stained glass surface explains each value, and the `mat`
command changes them like any other attribute.
[`mat author`](#painting-material-maps-mat-author) paints the glass mask.

## The `mat` command

Materials can be examined and modified at run time.

| Command | Meaning |
|---|---|
| `mat help` | print usage |
| `mat print [name] [map]` | print the material at the crosshair, or the named one, with every attribute and its current value (the `texture_*` lines first, the rest alphabetical), and show its albedo in the top-right corner — or the map named: `normals`, `emissive`, `mask`, `roughness`, `metallic`, `height` (`mat print normals`) |
| `mat view [stage<N>] [map]` | **(new)** only show that picture — or what stage N of a Quake III shader draws, or that stage's own roughness, metallic or normals map (`mat view stage2 roughness`) |
| `mat which` | **(new)** say **where** the current material is defined — file and line number, or "automatically generated" |
| `mat author [map]` | **(new)** paint the material's maps with a brush in photo mode. See [Painting material maps](#painting-material-maps-mat-author) |
| `mat stage<N> <setting> <value>` | **(new)** one stage of a Quake III shader: `map` (its image; `map off` leaves the stage out), or a surface of its own where it shows — `roughness_override`, `metalness_factor`, `specular_factor`, `bump_scale`, `texture_roughness`, `texture_metallic`, `texture_normals`, `emissive_factor`. `none` takes a setting away. In a `.mat` file: `stage2_roughness_override 0.8` |
| `mat view_weapon [N] <command>` | **(new)** any of these for the gun in your hands instead of the crosshair's material (`mat view_weapon print`). Alone, it lists the gun's materials and their N |
| `mat decal <command>` | **(new)** any of these for the Doom 3 decal (blood, a stain, dirt) over the surface at the crosshair, which the crosshair otherwise looks straight through: `mat decal print`, `mat decal roughness_override 0.2`, `mat decal author`, `mat decal create_instance`. `mat print` on the floor names the decal over it. A roughness, metallic or normal map, or a `roughness_override`, `specular_factor`, `metalness_factor` or `bump_scale` stated on a decal gives the floor under it that surface wherever the decal covers it, by how much it darkens there (a blood splat almost fully, its white margin not at all). Decals with nothing stated draw as before; `pt_d3_decal_surface 0` draws every decal as colour only. `mat author` paints a decal's roughness, metallic and normal maps |
| `mat create_instance` | give the surface at the crosshair its own material, so it can be tuned without affecting other uses of the same texture. Writes an empty section to `materials/<map>.mat` and reloads. On a placed model (a torch, a lamp) it gives that one model its own material, keyed on where it stands, so each torch can have its own `emissive_factor` and `light_factor` |
| `mat split_face_emissive [emissive texture]` | **(new)** give the flat face of a Doom 3 model at the crosshair - a desk lamp's underside - a material of its own, on every copy of that model, even where the model's texture uses the same pixels for another face (the lamp's top). The face becomes `<material>#<hash>`, an instance that inherits everything from the material, with a `split_faces <model file>:<triangles>` line in `materials/doom3.mat`; the model is rebuilt at once. `mat author` on the face then paints its own maps (4 = emissive), or the texture named becomes its `texture_emissive`. Run again on another face of the same model to add it; on a face already split, it puts it back. Doom 3 model files only (`.lwo`, `.ase`) |
| `mat reload` | **(new)** re-read every `.mat` file from disk, and any texture saved since it was loaded, re-apply per-map overrides and MD5 inheritance, re-detect sidecars, and rebuild. Auto-generated materials are left alone, and the count of each is reported |
| `mat save` | **(new)** write what `mat <attribute> <value>` changed back into the `.mat` entries those materials came from — only those lines; the old file is kept as `.bak`. A material with no entry yet (every Team Arena texture, for one) gets a new one at the end of its game's main file: `quake3.mat`, `quake1.mat` or `rerelease.mat` |
| `mat save <filename> [all] [force]` | write the active materials to a new file. `all` saves everything rather than only the undefined ones; `force` overwrites an existing file |
| `mat <attribute> <value>` | set one attribute of the material at the crosshair |

`mat reload` and `mat <attribute> <value>` rebuild whatever the change actually
touches — some material changes reclassify a mesh as transparent or masked, which
affects the static model BLAS, and emissive changes have to reach the light
lists.

## Painting material maps: `mat author`

`mat author` paints a material's **roughness**, **metallic**, **normal**,
**emissive** and **height** maps (and a stained glass texture's **glass** mask)
with a mouse brush, straight onto the surfaces
in the running game, or onto a flat view of the map. It works in both path
tracers (Direct3D 12 and Vulkan).

Aim the crosshair at the surface and type `mat author`, or
`mat author roughness` (`metallic`, `normals`, `emissive`, `height`, `glass`) to start on that map.
The game pauses into [photo mode](#photo-mode) and a panel opens in the top-left
corner.
If photo mode accumulates, it keeps accumulating, and every change restarts the
accumulation the way a camera move does. The console prints a summary of the
controls when it starts.

There is no round trip through an image editor and no restart: each stroke
shows in the path-traced picture as you paint it, under the map's own light,
and **Save** writes the map files and the `.mat` entry that uses them.

### Example: making a Quake ceiling panel glow

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/QRTX_mat_author1.jpg)

Quake's `textures/q1/mg_tech04_8g` is a light fitting set in the ceiling, but
nothing marks any of it as glowing, so it sits dark. With the crosshair on it,
`mat author` pauses into photo mode and opens the panel (left); **Tab** opens
the map view (right). The panel is on the **normal** map, which this texture
doesn't have yet (*no normals map: painting makes one*). Under the map
buttons are the normal's direction dial and intensity, the tools (brush,
spray, hatch, noise, blur, fill), falloff, the stroke (free, line, rect), the
lock, the selection shapes with the normals' **out** / **in** lean, the map
view settings, the flashlight, undo, redo and save, and the keys at the
bottom. The map view shows the 32 x 32 texture texel for texel, with the map
laid over it at 60%.

![image](https://github.com/mstewart248/Q2RTX-MOD/blob/master/rerelease/screenshots/QRTX_mat_author2.jpg)

The same panel on the **emissive** map (**4**), after one **rect** stroke over
the lamp's bright middle at 100% brightness (as bright as the texture) in its
own colours. The first stroke made the material its own emissive map,
`mg_tech04_8g_emit.png`, and the panel now glows in the render and lights the
ceiling round it. In the map view a purple veil covers everything that doesn't
glow, so the painted part is the only part left in its own colours. The panel
counts **1 painted map not saved** until **Save** writes the PNG under
`materialDev/` and points the material's `.mat` entry at it.

### Controls

| Input | Does |
|---|---|
| hold **right mouse** | look around; **WASD** / **Q E** fly (**Shift** fast, **Ctrl** slow); **Ctrl + right mouse** zooms |
| **H**, or the panel's **home** | the camera back where it started: the player's eye, unzoomed |
| (painting the gun in hand) | flying the camera away keeps the gun where it is, so you can paint it from any side; your own body is left out so it can't shadow or reflect onto it. Any other material goes third person, as photo mode does. `mat_author_keep_gun 0` turns this off |
| **C**, or the panel's **flashlight** | a light at the camera, pointing where it looks, on or off (`mat author light [on\|off]`). The slider beside the button sets its brightness, where 100% is the game's flashlight (`mat_author_light_scale`); `mat_author_light_cone` sets its cone, 90 degrees across by default. It doesn't light the fog |
| **left mouse** | paint (or press a panel control) |
| **Alt + left mouse** | switch to the material under the brush |
| **mouse wheel**, **[ ]** | brush size; in rectangle mode, the rectangle's corner radius |
| **Shift + wheel** | the value being painted |
| **Ctrl + wheel** | falloff |
| **1**–**5** | the map: roughness, metallic, normals, emissive, height |
| **6** | the glass mask, on a stained glass material only |
| **X** | on the glass mask: paint glass, or paint wall |
| **L** | line mode on or off |
| **R** | rectangle mode on or off: press at one corner, let go at the other |
| click a slider's **number box** | type a value; **Enter** takes it, **Esc** leaves it as it was |
| **wheel** or **← →** over a slider | step it by one (**Shift**: ten) |
| **Shift** while dragging a slider | finer still (sliders already move the cursor at `mat_author_slider_speed`, 0.25) |
| **T** (**Shift + T** back) | next tool: brush, spray, hatch, noise, blur, fill |
| **G** | fill on or off |
| **F** / **P** | lock painting to the face / the piece under the brush. **Shift** adds or removes one; **F** or **P** over the lock, or **U**, unlocks |
| **M** (**Shift + M** back) | selection shape: rectangle, ellipse, lasso, then back to painting. Left-drag selects; **Shift** + drag adds, **Ctrl** + drag takes away, a click drops it. Drag on the selection to move it, or on a side of the last rectangle or ellipse to resize it |
| **Ctrl + A** / **Ctrl + D** / **Ctrl + I** | select all / drop the selection (**Ctrl + Shift + D** brings it back) / invert it |
| **Tab** | the map view (a flat view of the map, paintable) |
| **Shift + Tab**, or the panel's **half size** | the map view at half its size, out of the way of the gun (`mat author half [on\|off]`, `mat_author_map_half`) |
| **O** | the base texture under the map in the map view, or the map alone |
| **Ctrl + Z** | undo, on the map being painted |
| **Ctrl + Y**, **Ctrl + Shift + Z** | redo, on the map being painted |
| **Ctrl + S** | save |
| **Esc** | leave |

### What gets painted

* **The brush is sized in texels of the map being painted**, up to 512, and the
  texels it is about to change are outlined on the surface (and in the map
  view). A map tiles over the world, so painting one wall paints every use of
  that texture; mirrored UV halves on a model paint together.
* **Roughness** and **metallic** paint a value from 0 to 100%, starting at
  100% roughness and 0% metallic (a texture with no maps).
* **Normals** paint a *direction* and an *intensity*. The direction is a tilt
  relative to the screen, converted per surface to its texture axes; in the map
  view it is relative to the image. Intensity 0 paints flat.
* **Emissive** paints a colour and a glow strength. Black erases glow.
* **Height** paints the [parallax occlusion](#path-tracer) height map
  (`texture_height`) as a grey value from 0 to 100%. White is the top and black
  is `displace_in` below it, so with the default `displace_out 0` white is the
  surface itself and painting darker carves into it: mortar lines, dents,
  grooves. With `displace_out` set, white rises above the surface, and the panel
  shows where the surface level falls (`in / (in + out)`) and both depths. The
  relief updates as you paint. The brush follows the flat surface rather than
  the relief, so at a grazing angle the outline sits a little off what you see;
  the map view paints exactly.
* **Glass** (stained glass only) paints which texels of the texture are the
  glass and which are the surface round it: a frame, or the wall the window is
  set in. The button and the **6** key only show up on a stained glass
  material. Each texel is glass (white) or wall (black), with nothing in
  between, so a soft brush edge, the blur, noise and brightness range all cut
  at 50%. Pick what to paint with the panel's **glass** / **wall** buttons,
  **X**, or **Shift + wheel**. A new mask starts all glass, which looks the same
  as having no mask. Glass glows and lets the window light through. Wall is an
  ordinary surface with the material's own maps and no glow. The look and the
  light through the glass update as you paint. The soft fill light and the
  window light's bounding box are measured when the map loads, so they catch up
  the next time it loads. The mask is the material's `texture_stained_mask`.
* **A material with no map in that slot** gets one on the first stroke. It
  starts out looking exactly as the surface did — roughness as the shader works
  it out without a map, a flat normal map, black emission, a height map flat at
  the surface — at the size of the base texture.
* **The panel warns when the map can't show**, with a **fix** button:
  `specular_factor 0` (no shine), a `roughness_override` that acts as a floor
  under the map, `metalness_factor 0`, `bump_scale 0`, `emissive_factor 0`, and
  for height `displace_in` and `displace_out` both 0, `pt_pom 0` or
  `pt_pom_scale 0`. A material fix is saved into the `.mat` with the maps; a
  `pt_pom` fix is a console setting for the session.
* **Under the brush** the panel shows the average of the texels the brush
  covers: 0% and 100% under it read 50%.
* **Upscale** (roughness, metallic and emissive): the panel's **upscale**
  slider, 1x to 4x, draws that map 2-4 times its size with nearest-neighbour
  upscaling. With texture filtering on, a low-resolution map (Quake 1's
  64 x 64) blends each texel into the next up close, so a shine that changes
  from texel to texel turns into a blurry smear. Upscaled, each texel becomes a
  2x2 to 4x4 block and the filter only softens a thin edge between texels. You
  get what `pt_nearest 1` shows, on this material only. You still paint the map
  at its own size, and the file stays that size. Only the texture on the GPU is
  bigger. The line under the slider shows the size it is drawn at. The
  slider sets the material's `rough_scale`, `metal_scale` or `emissive_scale`,
  which **Save** writes into its `.mat` entry. A Quake III stage's own roughness
  and metallic maps follow the material's.

### Brushes and tools

* **The brush is round**, its size in texels across.
* **Strokes**: **free**, **line** or **rect**, on the panel or **L** / **R**, or
  `mat author free`, `mat author line`, `mat author rect [corner radius]`.
* **Falloff** softens the outer part of the brush. Each texel is blended from
  what was there by the stroke's highest weight on it, so a soft stroke blends
  into the existing map rather than wiping it, and a second stroke builds on the
  first.
* **Line**: press where the line starts and let go where it ends. Until then the
  brush is shown swept along it; on release the whole line is painted as one
  stroke, with any tool but fill. On a model, a line stays on the part of the
  map it starts on (its UV island). It stops at that part's edge rather than
  crossing the map into other parts, which would land pieces of it elsewhere on
  the model. If the cursor leaves that part, the end stays where it last was on
  it. Lines on the world and in the map view go wherever you draw them.
* **Rectangle**: press on the texel at one corner and let go on the one at the
  other. Until then the rectangle is outlined; on release every texel in it is
  painted as one stroke, with any tool but fill. Its corners are rounded by the
  **corner radius** in texels (panel slider, or the wheel while in this mode),
  never more than half its shorter side. Falloff softens the outer part of its
  half-width.
* **Numbers**: every slider has a box with its number (percent, texels or
  degrees; the normal's direction too). Click it and type, then **Enter**.
  Sliders snap to whole numbers.
* **Tools**:

| Tool | Does | Its setting |
|---|---|---|
| brush | paints the value | — |
| spray | paints random texels for as long as the button is held | density |
| hatch | crossed diagonal lines, fixed to the texel grid so strokes line up | spacing in texels |
| noise | the value give or take an amount, fixed per texel for the stroke | amount |
| blur | smooths what is already there | strength |
| fill | fills the lock and/or selection; with neither, floods neighbouring texels within a tolerance of the clicked one, by the map's values or by the base texture's colour | tolerance |

### Locks: one face or one piece

**F** locks painting to the flat **face** under the brush: the triangles joined
by shared edges whose normals stay within 12° of the one picked. **P** locks it
to the **piece**: everything connected to it, such as one metal join in a
model's arm. The lock works on map geometry and on models. Outside it the
surface is darkened, its edge is drawn in cyan, and the brush paints nothing
there. Fill fills it in one click. The lock bleeds two texels past its own
triangles into texels nothing else uses, so a seam is left without an unpainted
rim.

### Selections and brightness ranges

**M** (or the panel's **select** row) picks a selection shape: **rect**,
**ellipse** or **lasso**. The left button then drags out a selection instead of
painting, on the surface or in the map view. **Shift** + drag adds to the
selection, **Ctrl** + drag takes away from it, and a click that drags nothing
drops it. **Ctrl + A** selects the whole map, **Ctrl + D** drops the selection
(**Ctrl + Shift + D** brings it back) and **Ctrl + I** inverts it. Picking a
painting tool or stroke, or pressing **M** past lasso, goes back to painting.
In the map view a selection can start off the image and run past its edges, so
it takes every texel along them. The part past an edge is cut off; it doesn't
wrap round to the other side.
The same from the console: `mat author select rect|ellipse|lasso|off|all|none|invert|back`.

**Moving and resizing a selection.** While a select shape is picked, the last
rectangle or ellipse you made keeps handles, as GIMP's tools do. Hover just
inside one of its sides and that side's band lights up: orange in the map view
(where the ellipse's box is drawn too), a cyan-edged box on the surface. Drag
it to move that side, so the shape gets wider or narrower, or taller or
shorter. A corner moves two sides at once, and a side pulled past the opposite
one flips the shape. Drag anywhere else inside that box, or on any selected
texel, and the **whole selection** moves with the cursor, every shape of it, a
texel at a time. On a tiled surface it goes to the place on the map the cursor
is over, so one selection can be used in place after place. The cursor says
what a press will do (**width**, **height**, **size** or **move**). A click
that moves nothing still drops the selection. To draw a new shape that starts
inside the old selection, hold **Shift** or **Ctrl**, or drop it first with
**Ctrl + D**.

A selection is kept in the map's own coordinates, so it lies on every map of
the material (roughness, metallic and the rest) whatever their sizes. It shows
the way a lock does, darkened outside with a cyan edge, and in the map view
with marching ants along its shapes. **All painting stays inside it**, every
tool, and inside the lock too when both are on. Fill fills it in one click.
Switching to another material or Quake III stage drops it.

**Brightness range.** With a selection (or select mode on), the panel shows
**dark** and **bright** values and an **apply** button. Apply sets every
selected texel of the map being painted from how bright the base texture is
there: the darkest texel of the selection gets **dark**, the brightest gets
**bright**, and everything in between is spread in a straight line. Set the
metallic map's range to 30 and 50 and the selection becomes 30% to 50%
metallic, following the texture's own light and dark. Put **bright** below
**dark** to give brighter texels less (shinier highlights on a roughness map,
for example). Make them equal for a plain fill. The darkest and brightest are
the selection's 1st and 99th percentile, so a few stray texels don't set the
spread, and the panel shows that spread (`base 12-48%`). Works on roughness,
metallic, height and emissive brightness (0–200%), not normals. With nothing
selected it applies to the whole map. Each apply is one undo step. From the
console: `mat author range <dark%> <bright%>`.

**Normals out / in.** On the normal map, with a selection, the panel shows a
**bevel** slider and **out** / **in** buttons in place of the brightness range.
With a lock on as well, only the part of the selection inside the lock leans. **Out** leans every selected texel's normal away from the
nearest edge of the selection, so it stands up: an ellipse becomes a dome, a
rectangle a raised plate. **In** leans them towards the edge, so the selection
sinks into a dish or a recess. The lean at the edge is the panel's
**intensity**, and it falls to none at **bevel** texels in from the edge, with a
flat top past that. Bevel **0** takes it all the way to the selection's middle:
a round dome. A small bevel gives a plate with rounded edges. The edge is
measured over the texture's tiling, so a selection running off one side of the
map carries on from the other. The selected texels' normals are replaced, not
added to, and each press is one undo step. From the console:
`mat author lean out|in [bevel]`.

### Photo mode at half the rays

While the tool is open, photo mode's accumulation lights only half the
pixels each frame (a blue-noise pattern that moves every frame, each lit
pixel counted twice). The tool responds faster, and the photo converges to
the same picture at full resolution; the progress counter takes twice as many
frames to reach 100%, the same samples per pixel as before.
`mat_author_sparse` sets the fraction (default 0.5; 0 or 1 = every pixel).
It saves time only where `pt_sparse` does: with tile compaction on (ray
query, one GPU).

### The map view

**Tab** shows the map flat, like `mat print`'s preview, and it can be painted
too. The wheel zooms and the right button drags it. The base texture is drawn
underneath, with the map laid over it at an opacity set on the panel (**O**
shows the map alone). A lock shows here as well.

The emissive map is shown differently: the texture itself, as bright as it
glows (50% is half as bright, 200% twice), with a purple veil over whatever
glows less. The veil is at full strength over 0%, and the panel's slider sets
how strong that is. Before the first stroke, the view shows the glow the
material already has. The caption gives the brightness under the cursor.

### Quake III shader stages

A Quake III shader drawn in stages gives each stage its own surface where it
shows (see `mat stage<N>`). The panel's **maps** row picks what to paint: the
material's own maps, or one stage's — its `stage<N>_texture_roughness`,
`_metallic` or `_normals`. The same choice from the console is
`mat author stage <N>` (or `stageN`), and `mat author stage mat` goes back to
the material's maps. A stage's map is read through that stage's `tcMod`s
(scale, scroll and rotate, but not turb), and so is the brush; a `clampMap`
stage clamps. A stage has no emissive map of its own (its glow is
`stage<N>_emissive_factor`) and no height map. The `$lightmap`, environment-mapped stages and
stages with no image have nothing to paint and are greyed out, with the reason
given. A stage's new roughness or metallic map is the size of the stage's
picture.

### Undo and saving

Each stroke is one undo step, up to 128 of them or 512 MB in all. **Undo and
redo only touch the map being painted**: switching to another map or material
and pressing **Ctrl + Z** never reaches back into the one before. Each map
keeps its own history, there when you come back to it, and the panel's undo
and redo buttons show how many steps that map has. Painting stays in memory
until it is saved. Leaving with **Esc** or `mat author off` keeps the
paint and the undo history and warns that it is **not saved**; `mat author`
carries on from there.

**Ctrl + S**, the panel's **Save** or `mat author save` writes every painted
map:

* **A loose PNG or TGA** is overwritten in place, and the old file is kept as
  `.bak`. A one-channel 16-bit map stays 16-bit (a 16-bit height map keeps its
  fine steps). Normals and emissive can't be painted into one.
* **Anything else** — a texture inside a `.pak`, a JPG, or a map the first
  stroke created — is written as a new PNG under `materialDev/`, and every
  material that uses it is pointed at the new file. A Quake II texture's goes
  into the game folder (`rerelease/materialDev`); a Quake III material's (one
  from `baseq3/materials`, such as `quake3.mat`) goes into
  `baseq3/materialDev`, next to the rest of Quake III's. The `.mat` entries are then
  updated the way [`mat save`](#the-mat-command) does: only those lines change,
  and the old `.mat` is kept as `.bak`.

## Per-map settings: `mapcvar`

```
mapcvar <name> <value>
```

Sets a cvar **for the current map only**, remembering what it was so the next map
load puts it back. This is what a per-map `maps/<name>.cfg` actually wants.

The alternative — set the cvar in the map's cfg and `reset` it in
`maps/default.cfg` — restores the cvar's **compiled-in default**, not the
player's value, so a player running `cl_fog 1` everywhere would silently be
dropped to `cl_fog 0` by every map that touched it. `mapcvar` restores what they
actually had.

* A map whose cfg sets it → gets its value.
* The next map, cfg silent → back to the player's value.
* The same cvar set twice in one map's cfg → latched once, at the value the
  player had on entry.
* The player setting it themselves, from the menu or the console → they now own
  it; the map's override is forgotten and the next map load will not put the old
  one back.
* `q2config.cfg` is written at the player's own value, not the map's, so a
  per-map override cannot leak permanently by quitting while stood on that map.

`maps/<mapname>.cfg` is exec'd on map load, immediately after
`maps/default.cfg`. Fog is the main user: see
[`rerelease/maps/lights/`](rerelease/maps/lights) for placed lights, and the
per-map cfgs for the fog knobs each map sets.

---

## Additional Information

  * [Client Manual](doc/client.md)
  * [Server Manual](doc/server.md)
  * [Announcement Article](https://www.nvidia.com/en-us/geforce/news/quake-ii-rtx-ray-tracing-vulkan-vkray-geforce-rtx/)
  * [Ray-Tracing Deep Dive](https://www.nvidia.com/en-us/geforce/news/geforce-gtx-dxr-ray-tracing-available-now/)
  * [Path Tracer Overview Video](https://www.youtube.com/watch?v=BOltWXdV2XY)
  * [GDC 2019 Presentation](https://www.gdcvault.com/play/1026185/)

Many source files carry long comments explaining a whole subsystem, and they are
the real documentation for it:

  * [lightedit.c](src/client/lightedit.c) — the light placement system
  * [mapfog.c](src/client/mapfog.c) — the rerelease's per-map fog, and how its
    authored numbers become the shape of the medium
  * [dynamiclights.c](src/client/dynamiclights.c) — the `dynamic_light` entity,
    measured across every shipped map
  * [footsteps.c](src/client/footsteps.c) — surface-dependent footsteps
  * [g_localize.c](src/baseq2/g_localize.c) — localized map strings
  * [g_nav.c](src/baseq2/g_nav.c) — the `.nav` mesh format, including the two
    things it will catch you out on
  * [blood.c](src/refresh/vkpt/blood.c) — why blood is geometry and not particles
  * [froxel_shared.h](src/refresh/vkpt/shader/froxel_shared.h) — the froxel grid
  * [vertex_buffer.c](src/refresh/vkpt/vertex_buffer.c) — the per-light
    volumetric scale classes
  * [reflex.h](src/refresh/vkpt/reflex.h) — Reflex with no SDK
  * [DLSSG.h](src/refresh/vkpt/DLSSG.h) — the DLSS Frame Generation shim
  * [asvgf.glsl](src/refresh/vkpt/shader/asvgf.glsl) — the denoiser filters
  * [path_tracer.h](src/refresh/vkpt/shader/path_tracer.h) — the path tracer
  * [tone_mapping_histogram.comp](src/refresh/vkpt/shader/tone_mapping_histogram.comp) — tone mapping

## System Requirements

### Operating System

|             | Windows    | Linux        |
|-------------|------------|--------------|
| Min Version | Win 10 x64 | Ubuntu 16.04 |

Only 64-bit builds are supported. A 32-bit configuration produces the dedicated
server only — the DLSS SDK ships no 32-bit library, and the path tracer is what
pulls DLSS in.

DLSS Super Resolution, Ray Reconstruction and Frame Generation require an NVIDIA
RTX GPU and a recent driver. Reflex uses `VK_NV_low_latency2` on Vulkan and NVAPI
on Direct3D 12. Everything else, including the path tracer and the volumetric
fog, runs on any GPU with Vulkan ray tracing, or, for the
[Direct3D 12 renderer](#direct3d-12-renderer), DXR 1.1.

### Software

|                                                         | Min Version |
|---------------------------------------------------------|-------------|
| NVIDIA GPU driver <br> https://www.geforce.com/drivers  | 460.82      |
| AMD GPU driver <br> https://www.amd.com/en/support      | 21.1.1      |
| git <br> https://git-scm.com/downloads                  | 2.15        |
| CMake <br> https://cmake.org/download/                  | 3.8         |
| Vulkan SDK <br> https://www.lunarg.com/vulkan-sdk/      | 1.2.162     |
| NVIDIA DLSS SDK <br> https://github.com/NVIDIA/DLSS     | current     |

The DLSS headers and import library are **not** vendored here. Clone
https://github.com/NVIDIA/DLSS and point the `DLSS_SDK2_PATH` environment
variable at it; CMake picks it up and defines `RG_USE_NVIDIA_DLSS`. Without it
the build still succeeds, with DLSS disabled (`CONFIG_USE_DLSS` is turned off and
a warning is printed). CI does this automatically — see
[.github/workflows/build.yml](.github/workflows/build.yml).

Frame Generation goes through NGX directly, so **no Streamline SDK is needed**,
and Reflex goes through a Vulkan extension (or, on Direct3D 12, NVAPI loaded from
the driver), so it needs no SDK either.

## Submodules

* [zlib](https://github.com/madler/zlib)
* [curl](https://github.com/curl/curl)
* [SDL2](https://github.com/libsdl-org/SDL)
* [stb](https://github.com/nothings/stb)
* [tinyobjloader-c](https://github.com/syoyo/tinyobjloader-c)
* [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers)
* [glslang](https://github.com/KhronosGroup/glslang) (optional, see the `CONFIG_BUILD_GLSLANG` CMake option)
* [openal-soft](https://github.com/kcat/openal-soft)
* [ogg](https://github.com/xiph/ogg), [vorbis](https://github.com/xiph/vorbis), [theora](https://github.com/xiph/theora) — for the rerelease's HD cinematics

## Build Instructions

  1. Clone the repository and its submodules from git:

     `git clone --recursive https://github.com/mstewart248/Q2RTX-MOD.git`

  2. Create a build folder named `build` under the repository root
     (`Q2RTX/build`).

     Note: this is required by the shader build rules.

  3. Copy (or create a symbolic link) to the game assets folder (`Q2RTX/baseq2`).

     Note: the asset packages are required for the engine to run. Specifically,
     the `blue_noise.pkz` and `q2rtx_media.pkz` files or their extracted
     contents. The package files can be found in the
     [GitHub releases](https://github.com/NVIDIA/Q2RTX/releases) or in the
     published builds of Quake II RTX.

  4. Set `DLSS_SDK2_PATH` to a clone of https://github.com/NVIDIA/DLSS. The
     path tracer needs the SDK's headers to build, even for a GPU without DLSS:
     the game checks at startup and hides every DLSS option when the GPU has
     none, so there is nothing to turn off at build time. CMake stops with a
     message if the path is missing or wrong.

  5. *Optional, Windows:* for the [Direct3D 12 renderer](#direct3d-12-renderer),
     run `python setup/fetch_agility_sdk.py`. It stages the Agility SDK headers
     in `extern/agility-sdk/include` and its runtime in `D3D12\` next to
     `q2rtx.exe`, and CMake then turns `CONFIG_D3D12_RENDERER` on by itself. It
     also needs the Vulkan SDK's `spirv-cross-c-shared` and `dxcompiler.dll`
     (`D3D12_VULKAN_SDK`, which defaults to `$VULKAN_SDK`).

  6. Configure CMake with either the GUI or the command line and point the build
     at the `build` folder created in step 2.

     `cd build`
     `cmake ..`

     **Note**: only 64-bit builds are supported, so make sure to select a 64-bit
     generator during the initial configuration of CMake.

     Note 2: when CMake is configuring `curl`, it will print warnings like
     `Found no *nroff program`. These can be ignored.

  7. Build with Visual Studio on Windows, make on Linux, or the CMake command
     line:

     `cmake --build .`

## Music Playback Support

Music playback from OGG files, if they can be located. Copy the CD tracks into a
`music` folder either next to the executable, or inside the game directory, such
as `baseq2/music`. The files should use one of these two naming schemes:

  - `music/02.ogg` for music copied directly from a game CD;
  - `music/Track02.ogg` for music from the version of Quake II downloaded from
    [GOG](https://www.gog.com/game/quake_ii_quad_damage).

Music playback is enabled when `ogg_enable` is set to 1. Volume is controlled by
`ogg_volume`. Playback controls, such as selecting the track or pausing, are
available through the `ogg` command. The rerelease's own `music/` folder is
picked up the same way.

Music playback support is using code adapted from the
[Yamagi Quake 2](https://www.yamagi.org/quake2/) engine.

## Photo Mode

When a single player game or demo playback is paused, normally with the `pause`
key, the photo mode activates. In this mode, denoisers and some other real-time
rendering approximations are disabled, and the image is produced using
accumulation rendering instead: the engine renders the same frame hundreds or
thousands of times with different noise patterns and averages the results. Once
the image is stable enough, you can save a screenshot.

The photo mode also has a **Depth of Field** effect which computes "true" DoF —
it works correctly through reflections and refractions and has no edge artifacts,
at the price of a lot of noise, so thousands of frames of accumulation are often
needed. Use the mouse wheel and `Shift`/`Ctrl` modifiers: wheel alone adjusts the
focal distance, `Shift+Wheel` adjusts the aperture size, and `Ctrl` makes the
adjustments finer.

Photo mode **opens at its sharpest**: entering it snaps the aperture to
`pt_photo_aperture` (default `0.01`) and leaving it puts back whatever the game
was using. The gameplay default of 2.0 world units is a heavy defocus at
converged quality, and the wheel adjust is multiplicative — 10% a click — so
getting a clean frame used to mean thirty clicks down every single time. Set
`pt_photo_aperture` negative to leave `pt_aperture` alone.

Photo mode also has free camera controls. Once paused, use `W/A/S/D` plus `Q/E`
to move up and down; `Shift` is faster and `Ctrl` slower. Move the mouse while
holding the left mouse button to change orientation, hold the right button and
move up or down to zoom, and hold both buttons and move left or right to adjust
camera roll.

`pt_accumulation_stats 1` adds a panel in the top left corner that stays up
while the image accumulates: how many frames have gone in, how long it has been
running, and how long it took to reach the target. Unlike the progress text it
never fades, so turn it off before taking the shot.

Fog in photo mode is marched per pixel at full resolution rather than read from
the froxel grid (`pt_fog_accum_march`), and ReSTIR GI is never used here, so the
converged image stays an unbiased reference.

Settings are in the game menu, or see `pt_accumulation_rendering`, `pt_dof`,
`pt_aperture`, `pt_freecam` and friends in the [Client Manual](doc/client.md).

## MIDI Controller Support

The console can be remote operated through a UDP connection, which allows
controlling in-game effects from input peripherals such as MIDI controllers. This
is useful for tuning graphics parameters such as the position of the sun, light
intensities, material parameters and filter settings — and it pairs well with the
light placement and material systems above.

You can find a compatible MIDI controller driver
[here](https://github.com/NVIDIA/korgi).

To enable remote access, set the following console variables *before* starting
the game, i.e. in the config file or through the command line:

```
 rcon_password "<password>"
 backdoor "1"
```

Note: the password set here should match the password specified in the korgi
configuration file.

Note 2: enabling the rcon backdoor allows other people to issue console commands
to your game from other computers, so choose a good password.

## Test Model

The engine supports placing a test model in any location, using any MD2, MD3 or
IQM model:

  - To use the material sampling balls model, download the `shader_balls.pkz`
    package from the [Releases](https://github.com/NVIDIA/Q2RTX/releases) page.
    Place or extract that package into your `baseq2` folder.
  - Run the game with the `cl_testmodel` variable set to the path of the test
    model.
  - Use the `puttest` command to place the test model at the current player
    location.
  - Adjust the test model animation speed with `cl_testfps` and its opacity with
    `cl_testalpha`.

## Support and Feedback

  * [GitHub Issue Tracker](https://github.com/mstewart248/Q2RTX-MOD/issues)

For the original Quake II RTX:

  * [GeForce.com Forums](https://forums.geforce.com/default/topic/1119082/geforce-rtx-20-series/quake-ii-rtx-installation-guide/)
  * [Steam Community Hub](https://steamcommunity.com/app/1089130)
  * [NVIDIA/Q2RTX issues](https://github.com/NVIDIA/Q2RTX/issues)

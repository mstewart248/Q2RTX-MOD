================================================================================
 QUAKE II RTX OVERDRIVE
================================================================================

A fork of NVIDIA's Quake II RTX that takes the path tracer forward and pairs it
with the content and game logic of the 2023 Quake II remaster.

This archive contains the engine, the renderers, every shader and all of the
fork's own authored content. The stock Quake II RTX media package comes in a
second archive (see 1a below). Neither contains any Quake II game data, because
that data is id Software's and cannot be redistributed. You supply that from
your own copy of the game.


--------------------------------------------------------------------------------
 1. WHAT YOU NEED TO ADD
--------------------------------------------------------------------------------

Extract this archive anywhere. You will have a folder containing q2rtx.exe next
to baseq2/ and rerelease/.

(a) THE STOCK QUAKE II RTX MEDIA  -  required

    A release comes as two zips, because GitHub limits one download to 2 GB:

        Q2RTX-Overdrive-<version>-win64.zip    this one
        Q2RTX-Overdrive-<version>-media.zip    the stock Quake II RTX media

    Extract the -media zip into the same place as this one. Both hold a
    Q2RTX-Overdrive folder, so they merge, and it adds two files:

        baseq2/q2rtx_media.pkz
        baseq2/blue_noise.pkz

    They are the same in every release. If you have them from an earlier
    one, copy them over instead of downloading the -media zip again.

(b) ORIGINAL QUAKE II  -  required

    Copy the pak files from your Quake II install into baseq2/ here:

        baseq2/pak0.pak
        baseq2/pak1.pak     (if you have it)
        baseq2/pak2.pak     (if you have it)

    On Steam these are under  steamapps/common/Quake 2/baseq2

(c) THE 2023 REMASTER  -  required for the rerelease campaign

    Copy the WHOLE rerelease folder out of your remaster install and merge it
    into the rerelease folder here, so you end up with:

        rerelease/Q2Game.kpf
        rerelease/baseq2/pak0.pak
        rerelease/baseq2/music/      (optional, see below)
        rerelease/baseq2/video/      (optional, see below)

    On Steam the source folder is  steamapps/common/Quake 2/rerelease
    The .exe and .dll files inside it are ignored; leave or delete them.

    Merge, do not replace. This archive already ships content in
    rerelease/overrides, rerelease/materials, rerelease/textures and
    rerelease/models, and those must survive the copy - they are what this
    project adds. Loose files always take priority over the archives, so the
    overrides win regardless of which order you copy in.

    Once rerelease/baseq2/pak0.pak is in place, q2rtx.exe starts in the
    remaster by itself, and the original Quake II is still in its menu
    (see 2).

(d) MUSIC AND CINEMATICS  -  optional

    Copy music/ and video/ from the remaster if you want them. They are large
    and purely optional; nothing else depends on them.

(e) QUAKE (2021 RE-RELEASE)  -  optional, for the Quake 1 campaigns

    Copy the episode folders out of Quake's rerelease folder into the id1
    folder here, so you end up with:

        id1/id1/pak0.pak            Quake
        id1/hipnotic/pak0.pak       Scourge of Armagon      (if you have it)
        id1/rogue/pak0.pak          Dissolution of Eternity (if you have it)
        id1/dopa/pak0.pak, id1/mg1/pak0.pak, ...  the other add-ons
        id1/<episode>/music/        (optional - each episode's soundtrack)

    On Steam the source folder is  steamapps/common/Quake/rerelease
    Copy every folder in it that holds a pak0.pak; the .exe, .dll and .kpf
    files beside them are not needed.

    Merge, do not replace. This archive already ships id1/materials,
    id1/materialDev and id1/maps - the Quake 1 materials, PBR maps and map
    settings this project adds. The game finds the episodes itself: the
    Quake 1 entries appear in the menu once a pak0.pak is in place, and
    nothing of Quake 1's loads without one.

(f) DOOM 3  -  optional, for Doom 3 and Resurrection of Evil

    The ORIGINAL Doom 3 (Steam's "DOOM 3", or a CD or GOG copy patched to
    1.3.1). Not the BFG Edition: its data is different and does not load.
    Copy its game folders next to q2rtx.exe here:

        base/pak000.pk4 ... base/pak008.pk4    Doom 3
        d3xp/pak000.pk4                        Resurrection of Evil (if you have it)

    On Steam the source folders are  steamapps/common/DOOM 3/base  and
    steamapps/common/DOOM 3/d3xp  - copying the two whole folders is fine.

    Doom 3 itself runs in d3engine/, which this archive ships (built from
    dhewm3; see licenses/doom3). Its materials, map settings and lights are in
    rerelease/, so install the remaster too (step 1c); the game then starts
    in it (2 below). Pick Single Player -> doom 3 (or doom 3: resurrection
    of evil). Those entries appear once the pk4s are in place. Doom 3 keeps
    its own settings and savegames in d3save/.


--------------------------------------------------------------------------------
 2. RUNNING IT
--------------------------------------------------------------------------------

    q2rtx.exe                       the 2023 remaster, when it is installed
                                    (1c); otherwise the original Quake II
    q2rtx.exe +set game baseq2      the original Quake II, always

With the remaster installed, Single Player -> quake ii lists both games:
quake ii original, then quake ii rerelease, call of the machine, the
reckoning, ground zero and quake ii 64. Pick the original there and the game
switches over to it before it starts. Both games use the same settings,
rerelease/q2config.cfg, so nothing changes when you go from one to the other.
Started with +set game baseq2, the original keeps its own settings in
baseq2/q2config.cfg.

Doom 3 and Resurrection of Evil (1f) are under Single Player as well.

If something does not load, run  path  in the console to see the search order,
and  whereis <file>  to find out which archive or directory a given file came
from.


--------------------------------------------------------------------------------
 3. REQUIREMENTS
--------------------------------------------------------------------------------

A ray tracing capable GPU and a current driver. DLSS Super Resolution, Ray
Reconstruction and Frame Generation need a compatible NVIDIA GPU; the renderer
runs without them.

The NVIDIA DLSS runtime DLLs are NOT included. To use DLSS, supply your own
copies and put them in the same folder as q2rtx.exe:

    nvngx_dlss.dll      Super Resolution
    nvngx_dlssd.dll     Ray Reconstruction
    nvngx_dlssg.dll     Frame Generation

Without them the game runs normally, and the menu does not show the DLSS
options whose DLL is missing. The same DLLs serve both RTX renderers.

USE CURRENT DLLS: version 310.9.16 or newer. Ray Reconstruction uses inputs
that older DLSS releases most likely do not handle. With an older
nvngx_dlssd.dll, such as one copied from another game's folder, turning Ray
Reconstruction on has crashed the game or drawn nothing but the particles,
while Super Resolution and Frame Generation kept working. The DLLs from a
current Streamline SDK release work (2.14.16, whose DLLs are 310.9.16.0):

    https://github.com/NVIDIA-RTX/Streamline/releases

The game does not use Streamline itself; it only needs the three DLLs. To see
a DLL's version, right-click it in Explorer -> Properties -> Details.

THE DIRECT3D 12 RENDERER is around 20% faster than the Vulkan one on the
developer's machine. Pick "rtx (direct3d 12)" under options -> graphics
settings -> renderer..., or type  vid_rtx 3  in the console.

On Windows 11 it runs as is. On Windows 10 it needs one DLL from Microsoft
that cannot be included here, the DirectX 12 Agility SDK runtime:

    1. Download version 1.620.1 of the Microsoft.Direct3D.D3D12 package
       ("Download package" on the page):
           https://www.nuget.org/packages/Microsoft.Direct3D.D3D12/1.620.1
    2. The file is a .nupkg. Rename it to .zip and open it.
    3. Copy  build/native/bin/x64/D3D12Core.dll  from it into a folder named
       D3D12 next to q2rtx.exe:

           D3D12/D3D12Core.dll

It has to be 1.620.1, the version the game is built against. Without it, on
Windows 10, the game says so in the console and stays on Vulkan.


--------------------------------------------------------------------------------
 4. WHAT IS IN HERE
--------------------------------------------------------------------------------

    q2rtx.exe                   the game
    q2rtxded.exe                dedicated server
    phonon.dll                  Steam Audio: 3D sound and occlusion
    nvflow.dll, nvflowext.dll   NVIDIA Flow: simulated fire and smoke
    d3engine/                   the Doom 3 engine and its two games (dhewm3,
                                GPLv3; no Doom 3 game data - see 1f)
    baseq2/gamex86_64.dll       game logic module
    baseq2/q2rtx_media.pkz      -media zip: stock art, textures, models, sky
    baseq2/blue_noise.pkz       -media zip: sampling noise the path tracer needs
    baseq2/shaders.pkz          compiled shaders, packed
    baseq2/shader_vkpt/         the same compiled shaders, loose
    baseq2/shader_d3d12/        compiled shaders for the Direct3D 12 renderer
    baseq2/                     sky definitions, materials, map configs, sounds
    rerelease/overrides/        the fork's texture override set
    rerelease/models/           PBR maps for the remaster's skeletal models
    rerelease/materials/        material definitions
    rerelease/textures/         additional textures
    rerelease/materialDev/      material authoring sources
    rerelease/maps/             map configuration
    id1/                        Quake 1's materials, PBR maps and map settings
                                (no Quake 1 game data - see 1e)
    readme.md                   full feature documentation and cvar reference
    changelog.md                upstream Quake II RTX change log
    license.txt, notice.txt     licensing
    licenses/steam-audio/       Steam Audio's licence and third-party notices
    licenses/nvidia-flow/       NVIDIA Flow's licence
    licenses/doom3/             the Doom 3 engine's licence (GPLv3 + id's terms)

Quake II RTX Overdrive is licensed under the GPL v2; see license.txt. The Doom 3
engine in d3engine/ is GPL v3 (licenses/doom3/COPYING.txt); its source is
dhewm3 1.5.5 with this project's src/doom3. The Quake II, Quake, Quake III and
Doom 3 game data files remain copyrighted by id Software under the original
terms and are not included here.

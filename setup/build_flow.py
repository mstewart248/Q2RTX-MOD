#!/usr/bin/env python3
"""
Build nvflow.dll and nvflowext.dll - the NVIDIA Flow 2 runtime (GPU smoke and
fire simulation) that src/refresh/vkpt/flow.c loads - from source.

    python setup/build_flow.py

Run from the repository root, in an x64 Visual Studio developer prompt with
CMake, Ninja and git on PATH. Without the two DLLs the game runs as before and
the Flow options stay hidden.

WHAT FLOW IS: a sparse-grid gaseous fluid solver (advection, combustion,
vorticity, pressure) that runs as Vulkan or Direct3D 12 compute. It lives in the flow/
directory of NVIDIA's PhysX repository, BSD-3 licensed; the licence is copied
to extern/flow/LICENSE.md and ships next to the DLLs.

WHAT IT DOES:

  * checks out flow/ of the pinned PhysX commit (a sparse git clone, ~10 MB
    instead of the whole repository);
  * downloads the Slang release Flow's dependencies.xml names and checks its
    SHA-256 - Flow's shaders are HLSL compiled by Slang at build time, to
    SPIR-V and (through DXC) to DXIL, and embedded in the DLLs;
  * takes DXC (dxcompiler.dll, 1.8.2505 or later, which signs DXIL itself)
    from the Vulkan SDK the game builds with: $VULKAN_SDK, else the newest
    C:/VulkanSDK/*; with no SDK (the CI runner installs none), Microsoft's own
    DXC release pinned in DXC, its SHA-256 checked;
  * adds setup/flow/ExternalVulkan.cpp and NvFlowVulkanExternal.h to the
    source and applies PATCHES (see there), so Flow can run on the game's own
    VkDevice and queue rather than creating a second device;
  * adds setup/flow/d3d12/ and NvFlowD3D12External.h: a Direct3D 12 backend,
    which Flow 2.2 does not have, for the game's D3D12 renderer (vid_rtx 3),
    on its ID3D12Device and queue the same way;
  * builds with setup/flow/CMakeLists.txt, which replaces Flow's premake and
    packman bootstrap (packman fetches its own Python and toolchain from
    NVIDIA's CDN; nothing here needs it).

OUTPUTS:

  * nvflow.dll and nvflowext.dll at the repository root, next to q2rtx.exe
    (gitignored as *.dll).
  * extern/flow/include: Flow's public headers plus NvFlowVulkanExternal.h
    and NvFlowD3D12External.h, written when absent. When present they must
    match this source, or the script stops - compiling against one version
    and loading another is how a struct layout silently goes wrong. Pass
    --update-headers after a bump.

Work files go to build-flow/ (gitignored); a second run reuses the checkout,
the Slang download and the CMake build.
"""

import argparse
import glob
import hashlib
import os
import shutil
import subprocess
import sys
import urllib.request
import zipfile

# NVIDIA-Omniverse/PhysX at the commit whose flow/ is Flow 2.2.0 (CHANGELOG.md).
PHYSX_REPO = 'https://github.com/NVIDIA-Omniverse/PhysX.git'
PHYSX_COMMIT = 'b97365c6ddb32fda8469bc788ec18024862b0368'

# The Slang version flow/dependencies.xml asks packman for, from Slang's own
# GitHub release instead: (url, SHA-256).
SLANG = {
    'win32': ('https://github.com/shader-slang/slang/releases/download/v2025.6.1/'
              'slang-2025.6.1-windows-x86_64.zip',
              '47ef4f7f2df17f9965612bc39e63dac0d9748985887339bb5f11f2d931c0cb61'),
}

# DXC for Flow's D3D12 shaders when no Vulkan SDK has one - the GitHub runner
# installs no Vulkan SDK, and without this the Windows build stopped here.
# Microsoft's release: (url, SHA-256, the dll inside the archive).
DXC = {
    'win32': ('https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.9.2609/'
              'dxc_2026_09_29.zip',
              'ad31b1fc8443175d204f77a611fdb3ef2ec42759bdc2f1167368de24a4a7e7f1',
              'bin/x64/dxcompiler.dll'),
}

# Files added to the Flow source: (file in setup/flow, destination under flow/).
ADDITIONS = [
    ('ExternalVulkan.cpp', 'source/nvflowext/vulkan/ExternalVulkan.cpp'),
    ('NvFlowVulkanExternal.h', 'include/nvflowext/NvFlowVulkanExternal.h'),
    ('NvFlowD3D12External.h', 'include/nvflowext/NvFlowD3D12External.h'),
    ('d3d12/DeviceD3D12.h', 'source/nvflowext/d3d12/DeviceD3D12.h'),
    ('d3d12/DeviceD3D12.cpp', 'source/nvflowext/d3d12/DeviceD3D12.cpp'),
    ('d3d12/ContextD3D12.cpp', 'source/nvflowext/d3d12/ContextD3D12.cpp'),
    ('d3d12/ResourcesD3D12.cpp', 'source/nvflowext/d3d12/ResourcesD3D12.cpp'),
    ('d3d12/ComputePipelineD3D12.cpp', 'source/nvflowext/d3d12/ComputePipelineD3D12.cpp'),
    # The sphere emitters of a step in two passes (see PATCHES, EmitterSphere.cpp).
    # The shader tool recompiles a shader only when its own text changes: after
    # a change to the .h alone, delete _generated/.../shaders/EmitterSphereBatchCS.hlsl.
    ('EmitterSphereBatchCS.hlsl', 'source/nvflowext/shaders/EmitterSphereBatchCS.hlsl'),
    ('EmitterSphereBatchParams.h', 'source/nvflowext/shaders/EmitterSphereBatchParams.h'),
    ('EmitterSphereBatch.inl', 'source/nvflowext/EmitterSphereBatch.inl'),
]

# Patches earlier versions of this script made, undone when a checkout still
# has them: (file under flow/, text as patched, text as in Flow's source).
REVERTS = [
    # Shaders were compiled for Vulkan only before the D3D12 backend.
    ('source/nvflowshadercompiler/ShaderPreprocessor.cpp',
     '    NvFlowUint64 slangPasses = 1u; // q2rtx: Vulkan only, see setup/build_flow.py\n',
     '    NvFlowUint64 slangPasses = 2u;\n'),
]

# Changes to the Flow source: (file under flow/, text, replacement, times the
# text occurs). Written with '\n'; matched against CRLF checkouts as well.
PATCHES = [
    # Windows builds compile every shader twice, for Vulkan and through DXC
    # for D3D12. Flow points Slang at a DXC under external/dxc that only
    # packman provides; setup/flow/CMakeLists.txt puts the Vulkan SDK's
    # dxcompiler.dll beside the shader compiler instead, where Slang's
    # default search finds it.
    ('source/nvflowshadercompiler/SlangCompiler.cpp',
     '        slangSession->setDownstreamCompilerPath(SLANG_PASS_THROUGH_DXC, kDxcPath.c_str());\n',
     '        // q2rtx: dxcompiler.dll beside this executable, see setup/build_flow.py\n', 1),

    # The D3D12 backend in setup/flow/d3d12 behind NvFlowGetDeviceInterface.
    ('source/nvflowext/NvFlowExt.cpp',
     'NvFlowDeviceInterface* NvFlowGetDeviceInterface_cpu();\n',
     'NvFlowDeviceInterface* NvFlowGetDeviceInterface_cpu();\n'
     '#if defined(_WIN32)\n'
     'NvFlowDeviceInterface* NvFlowGetDeviceInterface_d3d12(); // q2rtx: setup/flow/d3d12\n'
     '#endif\n', 1),
    ('source/nvflowext/NvFlowExt.cpp',
     '    if (api == eNvFlowContextApi_cpu)\n'
     '    {\n'
     '        return NvFlowGetDeviceInterface_cpu();\n'
     '    }\n',
     '    if (api == eNvFlowContextApi_cpu)\n'
     '    {\n'
     '        return NvFlowGetDeviceInterface_cpu();\n'
     '    }\n'
     '#if defined(_WIN32)\n'
     '    if (api == eNvFlowContextApi_d3d12) // q2rtx\n'
     '    {\n'
     '        return NvFlowGetDeviceInterface_d3d12();\n'
     '    }\n'
     '#endif\n', 1),

    # ExternalVulkan.cpp builds the device manager and device around the
    # game's instance and device; these flags keep Flow from destroying them.
    ('source/nvflowext/vulkan/DeviceVulkan.h',
     '    struct DeviceManager\n'
     '    {\n'
     '        void* vulkan_module = nullptr;\n',
     '    struct DeviceManager\n'
     '    {\n'
     '        NvFlowBool32 external = NV_FLOW_FALSE; // q2rtx: instance owned by the application\n'
     '        void* vulkan_module = nullptr;\n', 1),
    ('source/nvflowext/vulkan/DeviceVulkan.h',
     '    struct Device\n'
     '    {\n'
     '        NvFlowDeviceDesc desc = {};\n',
     '    struct Device\n'
     '    {\n'
     '        NvFlowBool32 external = NV_FLOW_FALSE; // q2rtx: device owned by the application\n'
     '        NvFlowDeviceDesc desc = {};\n', 1),
    ('source/nvflowext/vulkan/DeviceVulkan.cpp',
     '    ptr->loader.vkDestroyInstance(ptr->vulkanInstance, nullptr);\n'
     '\n'
     '    NvFlowFreeLibrary(ptr->vulkan_module);\n',
     '    if (!ptr->external) // q2rtx\n'
     '    {\n'
     '        ptr->loader.vkDestroyInstance(ptr->vulkanInstance, nullptr);\n'
     '\n'
     '        NvFlowFreeLibrary(ptr->vulkan_module);\n'
     '    }\n', 1),
    ('source/nvflowext/vulkan/DeviceVulkan.cpp',
     '    deviceQueue_destroy(ptr->deviceQueue);\n'
     '\n'
     '    ptr->loader.vkDestroyDevice(ptr->vulkanDevice, nullptr);\n',
     '    deviceQueue_destroy(ptr->deviceQueue);\n'
     '\n'
     '    if (!ptr->external) // q2rtx\n'
     '    {\n'
     '        ptr->loader.vkDestroyDevice(ptr->vulkanDevice, nullptr);\n'
     '    }\n', 1),

    # EmitterNanoVdbCS - the NanoVDB volume emitter, which the game never
    # uses - is 4.7 MB of SPIR-V: Slang inlines the whole NanoVDB tree walk
    # into it. Every other Flow shader is under 70 KB. The NVIDIA compiler
    # (driver 5xx, RTX 5070 Ti) did not finish it in minutes, and Flow builds
    # every op's pipelines inside createGrid, so the game hung at startup.
    # Compile it the first time a NanoVDB emitter actually runs instead.
    ('source/nvflowext/EmitterNanoVdb.cpp',
     '        NvFlowContextInterface_duplicate(&ptr->contextInterface, in->contextInterface);\n'
     '\n'
     '        EmitterNanoVdbCS_init(&ptr->contextInterface, in->context, &ptr->emitterNanoVdbCS);\n',
     '        NvFlowContextInterface_duplicate(&ptr->contextInterface, in->contextInterface);\n'
     '\n'
     '        // q2rtx: EmitterNanoVdbCS is compiled on first use, see setup/build_flow.py\n', 1),
    ('source/nvflowext/EmitterNanoVdb.cpp',
     '        ptr->contextInterface.destroySampler(in->context, ptr->samplerLinear);\n'
     '\n'
     '        EmitterNanoVdbCS_destroy(in->context, &ptr->emitterNanoVdbCS);\n',
     '        ptr->contextInterface.destroySampler(in->context, ptr->samplerLinear);\n'
     '\n'
     '        if (ptr->emitterNanoVdbCS.pipeline) // q2rtx: compiled on first use\n'
     '        {\n'
     '            EmitterNanoVdbCS_destroy(in->context, &ptr->emitterNanoVdbCS);\n'
     '        }\n', 1),
    ('source/nvflowext/EmitterNanoVdb.cpp',
     '            gridDim.z = 1u;\n'
     '\n'
     '            EmitterNanoVdbCS_addPassCompute(in->context, &ptr->emitterNanoVdbCS, gridDim, &passParams);\n',
     '            gridDim.z = 1u;\n'
     '\n'
     '            if (!ptr->emitterNanoVdbCS.pipeline) // q2rtx: see setup/build_flow.py\n'
     '            {\n'
     '                EmitterNanoVdbCS_init(&ptr->contextInterface, in->context, &ptr->emitterNanoVdbCS);\n'
     '            }\n'
     '            EmitterNanoVdbCS_addPassCompute(in->context, &ptr->emitterNanoVdbCS, gridDim, &passParams);\n', 1),

    # EmitterBoxCS, for a multisampled box: every cell of every block a box
    # touches tested eight points against it, each a full 4x4 transform into
    # the box's space - also for the cells far outside it, which are most of
    # them (a plasma beam's boxes are a few cells across, its blocks 32x16x16).
    # The cell's centre, transformed once, says the same for most cells: the
    # eight points are within a quarter cell of it along each world axis, so
    # within `reach` of it along each of the box's. Wholly outside by more
    # than that, the eight tests would add up to 0; wholly inside (and no
    # clipping planes), to exactly 1 (8 x 0.125). `slack` is ten times what
    # float rounding can move a point, and only cells nearer the edges than
    # that run the eight tests, as before - so what is written is the same,
    # bit for bit. Measured on the plasma beam (d3d12_flow_bench, 11-12).
    ('source/nvflowext/shaders/EmitterBoxCS.hlsl',
     '    return inBox ? 1.f : 0.f;\n'
     '}\n',
     '    return inBox ? 1.f : 0.f;\n'
     '}\n'
     '\n'
     '// q2rtx: 1 if all eight multisample points of the cell centred at worldPos\n'
     '// are inside the box (with no clipping planes), -1 if all are outside, 0 if\n'
     '// it is too near an edge to say - see setup/build_flow.py\n'
     'int multisampleBound(uint instanceIdx, float3 worldPos)\n'
     '{\n'
     '    float4x4 worldToLocal = gInstanceParams[instanceIdx].worldToLocal;\n'
     '    float3 axisX = abs(mul(float4(1.f, 0.f, 0.f, 0.f), worldToLocal).xyz);\n'
     '    float3 axisY = abs(mul(float4(0.f, 1.f, 0.f, 0.f), worldToLocal).xyz);\n'
     '    float3 axisZ = abs(mul(float4(0.f, 0.f, 1.f, 0.f), worldToLocal).xyz);\n'
     '    float3 origin = mul(float4(0.f, 0.f, 0.f, 1.f), worldToLocal).xyz;\n'
     '    float3 vidxToWorld = gInstanceParams[instanceIdx].vidxToWorld;\n'
     '    float3 position = gInstanceParams[instanceIdx].position;\n'
     '    float3 halfSize = gInstanceParams[instanceIdx].halfSize;\n'
     '    float3 centre = abs(mul(float4(worldPos, 1.f), worldToLocal).xyz - position);\n'
     '    float3 reach = 0.25f * (axisX * vidxToWorld.x + axisY * vidxToWorld.y + axisZ * vidxToWorld.z);\n'
     '    float3 magnitude = axisX * abs(worldPos.x) + axisY * abs(worldPos.y) + axisZ * abs(worldPos.z)\n'
     '        + abs(origin) + abs(position) + reach;\n'
     '    float3 slack = 1e-5f * magnitude + 1e-6f;\n'
     '    if (any(centre > halfSize + reach + slack))\n'
     '    {\n'
     '        return -1;\n'
     '    }\n'
     '    if (all(centre + reach + slack < halfSize) &&\n'
     '        gInstanceParams[instanceIdx].clippingPlaneCountCount == 0u &&\n'
     '        gInstanceParams[instanceIdx].clippingPlaneCount == 0u)\n'
     '    {\n'
     '        return 1;\n'
     '    }\n'
     '    return 0;\n'
     '}\n', 1),
    ('source/nvflowext/shaders/EmitterBoxCS.hlsl',
     '            float coverage = 0.f;\n'
     '            if (gInstanceParams[instanceIdx].multisample != 0u)\n'
     '            {\n',
     '            float coverage = 0.f;\n'
     '            // q2rtx: most cells settled from their centre, see multisampleBound\n'
     '            int bound = gInstanceParams[instanceIdx].multisample != 0u ? multisampleBound(instanceIdx, worldPos) : 0;\n'
     '            if (bound != 0)\n'
     '            {\n'
     '                coverage = bound > 0 ? 1.f : 0.f;\n'
     '            }\n'
     '            else if (gInstanceParams[instanceIdx].multisample != 0u)\n'
     '            {\n', 1),

    # EmitterMesh: the collision mesh's tree of faces - their boxes, a 32-bit
    # radix sort of them in eight passes, the tree over them - was built again
    # for every layer that collides, every step (EmitterMesh_executeSingleEmitter),
    # though it is a function of the mesh alone: the passes that build it read
    # the mesh's arrays and localToWorld and nothing of the layer, and with one
    # sub-step the step's time does not move a face. The game's mesh changes a
    # few times a second (flow.c flow_collision_update), so the tree is kept in
    # the op's buffers - which last across frames and are made again only to
    # grow, when the face count changes and with it the mesh's versions - and
    # built again only when the mesh (luid, versions, counts, localToWorld)
    # differs or there are sub-steps. The radix sort's eight passes leave its
    # output in the buffers its input was in, which getOutputBuffers gives as
    # they are. Team Arena's attract demo, 12-03: RadixSort1-3CS 0.11 ms a frame
    # for 13 sorts.
    ('source/nvflowext/EmitterMesh.cpp',
     '        NvFlowRadixSortInterface radixSortInterface = {};\n'
     '        NvFlowRadixSort* radixSort = nullptr;\n',
     '        NvFlowRadixSortInterface radixSortInterface = {};\n'
     '        NvFlowRadixSort* radixSort = nullptr;\n'
     '\n'
     '        // q2rtx: the faces\' tree last built, kept while the mesh is the same, see setup/build_flow.py\n'
     '        NvFlowBool32 treeValid = NV_FLOW_FALSE;\n'
     '        NvFlowUint64 treeKey[6] = {};\n'
     '        NvFlowFloat4x4 treeLocalToWorld = {};\n', 1),
    ('source/nvflowext/EmitterMesh.cpp',
     '        ptr->radixSortInterface.reserve(in->context, ptr->radixSort, face1Count);\n'
     '\n'
     '        for (NvFlowUint subStepIdx = numSubSteps - 1u; subStepIdx < numSubSteps; subStepIdx--)\n'
     '        {\n',
     '        ptr->radixSortInterface.reserve(in->context, ptr->radixSort, face1Count);\n'
     '\n'
     '        // q2rtx: the faces\' tree is the mesh\'s alone, not the layer\'s or the step\'s - see setup/build_flow.py\n'
     '        NvFlowUint64 treeKey[6] = { params->luid, params->meshPositionVersion, params->meshFaceVertexIndexVersion,\n'
     '            params->meshFaceVertexCountVersion, params->meshPositionCount, params->meshFaceVertexCountCount };\n'
     '        NvFlowBool32 treeCacheable = numSubSteps == 1u && params->meshPositionVersion != 0llu &&\n'
     '            params->meshFaceVertexIndexVersion != 0llu && params->meshFaceVertexCountVersion != 0llu;\n'
     '        NvFlowBool32 treeCached = treeCacheable && ptr->treeValid &&\n'
     '            memcmp(treeKey, ptr->treeKey, sizeof(treeKey)) == 0 &&\n'
     '            memcmp(&params->localToWorld, &ptr->treeLocalToWorld, sizeof(NvFlowFloat4x4)) == 0;\n'
     '        if (!treeCached)\n'
     '        {\n'
     '            ptr->treeValid = treeCacheable;\n'
     '            memcpy(ptr->treeKey, treeKey, sizeof(treeKey));\n'
     '            ptr->treeLocalToWorld = params->localToWorld;\n'
     '        }\n'
     '\n'
     '        for (NvFlowUint subStepIdx = numSubSteps - 1u; subStepIdx < numSubSteps; subStepIdx--)\n'
     '        {\n', 1),
    ('source/nvflowext/EmitterMesh.cpp',
     '            for (NvFlowUint64 face1BatchIdx = 0u; face1BatchIdx < face1Batches.size; face1BatchIdx++)\n'
     '            {\n'
     '                EmitterMeshBounds1CS_PassParams passParams = {};\n',
     '            // q2rtx: the tree\'s passes only when the mesh changed, see setup/build_flow.py\n'
     '            NvFlowBufferTransient* keyBuffer = nullptr;\n'
     '            NvFlowBufferTransient* valBuffer = nullptr;\n'
     '            if (treeCached)\n'
     '            {\n'
     '                ptr->radixSortInterface.getOutputBuffers(in->context, ptr->radixSort, &keyBuffer, &valBuffer);\n'
     '            }\n'
     '            else\n'
     '            {\n'
     '            for (NvFlowUint64 face1BatchIdx = 0u; face1BatchIdx < face1Batches.size; face1BatchIdx++)\n'
     '            {\n'
     '                EmitterMeshBounds1CS_PassParams passParams = {};\n', 1),
    ('source/nvflowext/EmitterMesh.cpp',
     '            NvFlowBufferTransient* keyBuffer = nullptr;\n'
     '            NvFlowBufferTransient* valBuffer = nullptr;\n'
     '            ptr->radixSortInterface.getInputBuffers(in->context, ptr->radixSort, &keyBuffer, &valBuffer);\n',
     '            // q2rtx: keyBuffer and valBuffer are declared above the tree\'s passes\n'
     '            ptr->radixSortInterface.getInputBuffers(in->context, ptr->radixSort, &keyBuffer, &valBuffer);\n', 1),
    ('source/nvflowext/EmitterMesh.cpp',
     '                EmitterMeshBounds2CS_addPassCompute(in->context, &ptr->emitterMeshBounds2CS, gridDim, &passParams);\n'
     '            }\n'
     '\n'
     '            //NvFlowReadbackBuffer_copy(in->context, &ptr->readback1,',
     '                EmitterMeshBounds2CS_addPassCompute(in->context, &ptr->emitterMeshBounds2CS, gridDim, &passParams);\n'
     '            }\n'
     '            } // q2rtx: the end of the tree\'s passes\n'
     '\n'
     '            //NvFlowReadbackBuffer_copy(in->context, &ptr->readback1,', 1),
    # ... and the box round the whole mesh, which the sort keys are quantised
    # in (EmitterMeshGenSortKeysCS), came from the last tree built, not this
    # mesh: Bounds1CS puts each 256 faces' box in bounds2, but the reduction
    # after it read bounds1 - the last tree's faces - into bounds2, and
    # Bounds3CS reduced the last tree's bounds3 into bounds4. Rebuilt every
    # step, the second step's tree was right; kept, the first one's keys - in
    # another mesh's box, most of them clamped - made boxes so loose that the
    # closest-face search took 25% longer (Team Arena's attract demo, 12-03).
    # bounds2 -> bounds3 -> bounds4, as the tree's own reduction after Tree1CS.
    ('source/nvflowext/EmitterMesh.cpp',
     '                passParams.bounds2In = bounds1Buffer;\n'
     '                passParams.bounds3Out = bounds2Buffer;\n',
     '                passParams.bounds2In = bounds2Buffer; // q2rtx: was bounds1Buffer, see setup/build_flow.py\n'
     '                passParams.bounds3Out = bounds3Buffer; // q2rtx: was bounds2Buffer\n', 1),

    # EmitterMeshClosestCS - the collision mesh's closest-face search, the
    # costliest pass of a step - ran for each layer that collides over every
    # block of the grid, whatever layer the block is of. Only EmitterMeshApplyCS
    # reads what it writes, and that takes the blocks of the pass's own layer
    # alone (its location.w test, before it reads closestIn): the search in
    # every other layer's blocks was thrown away. It was not cheap, either: the
    # cells' places come from the pass's layer's cell size, which for the layers
    # that share one (explosions, rocket trails, BFG, bubbles - and the far
    # railgun trail at Matt's 3) are the block's real ones, among the same
    # walls. So with L such layers holding gas the search was done L times over.
    # The same test, here: the same gas, bit for bit (the bench's dump, byte
    # for byte). d3d12_flow_bench fight (12-13): rockets and their blasts, 943
    # blocks on two layers - the search 0.45 -> 0.27 ms, Flow's passes 1.81 ->
    # 1.63; with a railgun's two layers colliding as well, 0.79 -> 0.35 and
    # 2.61 -> 2.17; ten rockets a second, 0.72 -> 0.39 and 4.67 -> 4.35.
    ('source/nvflowext/shaders/EmitterMeshClosestCS.hlsl',
     '        return;\n'
     '    }\n'
     '\n'
     '    float closestDistance = gParams.emptyMin.x;\n',
     '        return;\n'
     '    }\n'
     '    // q2rtx: only this layer\'s blocks - EmitterMeshApplyCS reads no others, see setup/build_flow.py\n'
     '    if (location.w != gParams.layerAndLevel)\n'
     '    {\n'
     '        return;\n'
     '    }\n'
     '\n'
     '    float closestDistance = gParams.emptyMin.x;\n', 1),

    # THE BLOCKS NEXT TO THE GAS (summaryAllocate.enableNeighborAllocation >= 2).
    # A block that holds gas asks for the blocks next to it, for its gas to
    # have somewhere to go. Along x Flow asks only on the side of the half
    # of the block the gas is in; along y and z it asks for all four,
    # wherever in the block the gas is. Those empty blocks are simulated as
    # the full ones are - every pass of a step is by the block - and they are
    # most of the grid: of a rocket fight's 1180 blocks 441 held smoke over
    # the threshold (d3d12_flow_bench fight, 12-13).
    #
    # From 2 up a layer asks for each of the six only when it has gas within a
    # margin of that face - gas by Flow's own test of a half, of the cells
    # within the margin: their most smoke over the threshold, or any with
    # speed. The margin is in the summary's cells (the velocity's, two of the
    # density's; a block is 16 x 8 x 8 of them), in the value's bits: 8-15
    # along y and z, 16-23 along x; none given is half the block. So 2 alone
    # is Flow's rule for x, used for y and z too; 2 | 4 << 8 | 4 << 16 is four
    # cells from every face (half a block of y or z, a quarter of x); and
    # 2 | 8 << 8 | 8 << 16 - the whole block across, half of it along - is
    # Flow's rule again. 1 (Flow's TRUE) is as it was, and so is every layer
    # that does not ask for more (flow.c pt_flow_lean_blocks). An older DLL
    # reads any of them as TRUE.
    ('source/nvflow/shaders/SummaryCS.hlsl',
     '            uint halfBlockDimX = (1u << gParams.table.blockDimBits.x) >> 1u;\n',
     '            uint halfBlockDimX = (1u << gParams.table.blockDimBits.x) >> 1u;\n'
     '            // q2rtx: the most speed and smoke within a margin of each face (low side\'s, high side\'s), see setup/build_flow.py\n'
     '            float4 q2MaxX = float4(0.f, 0.f, 0.f, 0.f);\n'
     '            float4 q2MaxY = float4(0.f, 0.f, 0.f, 0.f);\n'
     '            float4 q2MaxZ = float4(0.f, 0.f, 0.f, 0.f);\n'
     '            uint q2Lean = gLayerParams[layerParamIdx].enableNeighborAllocation;\n'
     '            uint3 q2Dim = uint3(1u << gParams.table.blockDimBits.x, 1u << gParams.table.blockDimBits.y, 1u << gParams.table.blockDimBits.z);\n'
     '            uint3 q2Margin = uint3((q2Lean >> 16u) & 255u, (q2Lean >> 8u) & 255u, (q2Lean >> 8u) & 255u);\n'
     '            if (q2Margin.x == 0u) { q2Margin.x = q2Dim.x >> 1u; }\n'
     '            if (q2Margin.y == 0u) { q2Margin.y = q2Dim.y >> 1u; }\n'
     '            if (q2Margin.z == 0u) { q2Margin.z = q2Dim.z >> 1u; }\n'
     '            q2Margin = min(q2Margin, q2Dim);\n', 1),
    ('source/nvflow/shaders/SummaryCS.hlsl',
     '                else\n'
     '                {\n'
     '                    maxSpeedSmoke.z = max(maxSpeedSmoke.z, speed);\n'
     '                    maxSpeedSmoke.w = max(maxSpeedSmoke.w, smoke);\n'
     '                }\n'
     '            }\n'
     '\n'
     '            maxSpeedSmoke = reduceMax4(sthreadIdx, maxSpeedSmoke);\n',
     '                else\n'
     '                {\n'
     '                    maxSpeedSmoke.z = max(maxSpeedSmoke.z, speed);\n'
     '                    maxSpeedSmoke.w = max(maxSpeedSmoke.w, smoke);\n'
     '                }\n'
     '                float2 q2SpeedSmoke = float2(speed, smoke);\n'
     '                uint3 q2Idx = uint3(threadIdx);\n'
     '                if (q2Idx.x < q2Margin.x) { q2MaxX.xy = max(q2MaxX.xy, q2SpeedSmoke); }\n'
     '                if (q2Idx.x >= q2Dim.x - q2Margin.x) { q2MaxX.zw = max(q2MaxX.zw, q2SpeedSmoke); }\n'
     '                if (q2Idx.y < q2Margin.y) { q2MaxY.xy = max(q2MaxY.xy, q2SpeedSmoke); }\n'
     '                if (q2Idx.y >= q2Dim.y - q2Margin.y) { q2MaxY.zw = max(q2MaxY.zw, q2SpeedSmoke); }\n'
     '                if (q2Idx.z < q2Margin.z) { q2MaxZ.xy = max(q2MaxZ.xy, q2SpeedSmoke); }\n'
     '                if (q2Idx.z >= q2Dim.z - q2Margin.z) { q2MaxZ.zw = max(q2MaxZ.zw, q2SpeedSmoke); }\n'
     '            }\n'
     '\n'
     '            maxSpeedSmoke = reduceMax4(sthreadIdx, maxSpeedSmoke);\n'
     '            q2MaxX = reduceMax4(sthreadIdx, q2MaxX);\n'
     '            q2MaxY = reduceMax4(sthreadIdx, q2MaxY);\n'
     '            q2MaxZ = reduceMax4(sthreadIdx, q2MaxZ);\n', 1),
    ('source/nvflow/shaders/SummaryCS.hlsl',
     '                    if (gLayerParams[layerParamIdx].enableNeighborAllocation != 0u)\n'
     '                    {\n'
     '                        if ((mask & 3) != 0u)\n'
     '                        {\n'
     '                            // allocate yneg, ypos, zneg, zpos\n'
     '                            mask |= 0x00F0;\n'
     '                        }\n',
     '                    if (q2Lean >= 2u)\n'
     '                    {\n'
     '                        // q2rtx: each of the six, for gas within the margin of its face\n'
     '                        if ((mask & 3) != 0u)\n'
     '                        {\n'
     '                            float q2Smoke = gLayerParams[layerParamIdx].smokeThreshold;\n'
     '                            float q2MinSmoke = gLayerParams[layerParamIdx].speedThresholdMinSmoke;\n'
     '                            float q2Speed = gLayerParams[layerParamIdx].speedThreshold;\n'
     '                            if (q2MaxX.y > q2Smoke || (q2MaxX.y > q2MinSmoke && q2MaxX.x > q2Speed)) { mask |= 0x0004; }\n'
     '                            if (q2MaxX.w > q2Smoke || (q2MaxX.w > q2MinSmoke && q2MaxX.z > q2Speed)) { mask |= 0x0008; }\n'
     '                            if (q2MaxY.y > q2Smoke || (q2MaxY.y > q2MinSmoke && q2MaxY.x > q2Speed)) { mask |= 0x0010; }\n'
     '                            if (q2MaxY.w > q2Smoke || (q2MaxY.w > q2MinSmoke && q2MaxY.z > q2Speed)) { mask |= 0x0020; }\n'
     '                            if (q2MaxZ.y > q2Smoke || (q2MaxZ.y > q2MinSmoke && q2MaxZ.x > q2Speed)) { mask |= 0x0040; }\n'
     '                            if (q2MaxZ.w > q2Smoke || (q2MaxZ.w > q2MinSmoke && q2MaxZ.z > q2Speed)) { mask |= 0x0080; }\n'
     '                        }\n'
     '                    }\n'
     '                    else if (gLayerParams[layerParamIdx].enableNeighborAllocation != 0u)\n'
     '                    {\n'
     '                        if ((mask & 3) != 0u)\n'
     '                        {\n'
     '                            // allocate yneg, ypos, zneg, zpos\n'
     '                            mask |= 0x00F0;\n'
     '                        }\n', 1),
    # THE SPHERE EMITTERS OF A STEP IN TWO PASSES. Flow ran each sphere emitter
    # as two dispatches of its own (EmitterSimpleCS: half the step into a
    # temporary texture, half back), on the density and again on the velocity.
    # A rocket's trail is three spheres a puff, so ten rockets and their blasts
    # were 160 dispatches a frame - 0.63 ms of GPU in a 3.4 ms step, and each
    # with 4 KB of constants to fill on the CPU (d3d12_flow_bench fight,
    # 12-13). setup/flow/EmitterSphereBatchCS.hlsl does a run of emitters as
    # one dispatch over the blocks they touch and one to copy the result back;
    # EmitterSphereBatch.inl is its CPU half and says what a run is. The gas is
    # the same bit for bit (the order of the emitters, each one's two half
    # steps, the 16-bit texture between them, Flow's own arithmetic): the
    # bench's dumps of an 8 s fight are identical files with it and without, at
    # three rockets a second and at ten with the railgun, 60 and 30 fps
    # (D3D12, 12-13). Ten rockets a second: 3.58 -> 2.98 ms of GPU a frame and
    # 0.95 -> 0.65 ms of CPU; at 30 fps 4.60 -> 3.40 and 1.27 -> 0.71. The
    # shader's header says what it took to get there - a driver ran the first
    # version wrong - and how to check a change to it. An emitter with a
    # negative traceDeltaTime is left to EmitterSimpleCS (flow.c:
    # pt_flow_sphere_batch 0).
    ('source/nvflowext/NvFlowExt.nfproj',
     'computeShader("shaders/EmitterSimpleCS.hlsl");\n',
     'computeShader("shaders/EmitterSimpleCS.hlsl");\n'
     'computeShader("shaders/EmitterSphereBatchCS.hlsl");\n', 1),
    ('source/nvflowext/EmitterSphere.cpp',
     '#include "shaders/EmitterSimpleCS.hlsl.h"\n',
     '#include "shaders/EmitterSimpleCS.hlsl.h"\n'
     '// q2rtx: the emitters of a step together, see setup/build_flow.py\n'
     '#include "shaders/EmitterSphereBatchParams.h"\n'
     '#include "shaders/EmitterSphereBatchCS.hlsl.h"\n', 1),
    ('source/nvflowext/EmitterSphere.cpp',
     '        NvFlowUploadBuffer constantBuffer = {};\n'
     '\n'
     '        NvFlowArray<NvFlowFloat4x4> oldLocalToWorlds;\n'
     '    };\n',
     '        NvFlowUploadBuffer constantBuffer = {};\n'
     '\n'
     '        NvFlowArray<NvFlowFloat4x4> oldLocalToWorlds;\n'
     '\n'
     '        struct EmitterSphereBatch* batch = nullptr; // q2rtx: EmitterSphereBatch.inl\n'
     '    };\n', 1),
    ('source/nvflowext/EmitterSphere.cpp',
     '    EmitterSphere* EmitterSphere_create(const NvFlowOpInterface* opInterface, const NvFlowEmitterSpherePinsIn* in, NvFlowEmitterSpherePinsOut* out)\n'
     '    {\n'
     '        auto ptr = new EmitterSphere();\n',
     '#include "EmitterSphereBatch.inl" // q2rtx\n'
     '\n'
     '    EmitterSphere* EmitterSphere_create(const NvFlowOpInterface* opInterface, const NvFlowEmitterSpherePinsIn* in, NvFlowEmitterSpherePinsOut* out)\n'
     '    {\n'
     '        auto ptr = new EmitterSphere();\n', 1),
    ('source/nvflowext/EmitterSphere.cpp',
     '        NvFlowUploadBuffer_init(&ptr->contextInterface, in->context, &ptr->constantBuffer, eNvFlowBufferUsage_constantBuffer, eNvFlowFormat_unknown, 0u);\n'
     '\n'
     '        return ptr;\n'
     '    }\n'
     '\n'
     '    void EmitterSphere_destroy(',
     '        NvFlowUploadBuffer_init(&ptr->contextInterface, in->context, &ptr->constantBuffer, eNvFlowBufferUsage_constantBuffer, eNvFlowFormat_unknown, 0u);\n'
     '\n'
     '        ptr->batch = EmitterSphereBatch_create(&ptr->contextInterface, in->context); // q2rtx\n'
     '\n'
     '        return ptr;\n'
     '    }\n'
     '\n'
     '    void EmitterSphere_destroy(', 1),
    ('source/nvflowext/EmitterSphere.cpp',
     '        EmitterSimpleCS_destroy(in->context, &ptr->emitterSimpleCS);\n'
     '\n'
     '        delete ptr;\n',
     '        EmitterSimpleCS_destroy(in->context, &ptr->emitterSimpleCS);\n'
     '\n'
     '        EmitterSphereBatch_destroy(in->context, ptr->batch); // q2rtx\n'
     '\n'
     '        delete ptr;\n', 1),
    ('source/nvflowext/EmitterSphere.cpp',
     '        for (NvFlowUint velocityIdx = 0u; velocityIdx < in->velocityParamCount; velocityIdx++)\n'
     '        {\n'
     '            const NvFlowEmitterSphereParams* params = in->velocityParams[velocityIdx];\n'
     '            EmitterSphere_executeSingleEmitter(ptr, velocityIdx, in, out, levelParams, velocityLevelParams, &valueTemp, params, NV_FLOW_TRUE);\n'
     '        }\n'
     '        for (NvFlowUint densityIdx = 0u; densityIdx < in->densityParamCount; densityIdx++)\n'
     '        {\n'
     '            const NvFlowEmitterSphereParams* params = in->densityParams[densityIdx];\n'
     '            EmitterSphere_executeSingleEmitter(ptr, densityIdx, in, out, levelParams, velocityLevelParams, &valueTemp, params, NV_FLOW_FALSE);\n'
     '        }\n',
     '        // q2rtx: in runs, two passes a run - EmitterSphereBatch.inl\n'
     '        EmitterSphereBatch_executeList(ptr, in, out, levelParams, velocityLevelParams, &valueTemp, in->velocityParams, in->velocityParamCount, NV_FLOW_TRUE);\n'
     '        EmitterSphereBatch_executeList(ptr, in, out, levelParams, velocityLevelParams, &valueTemp, in->densityParams, in->densityParamCount, NV_FLOW_FALSE);\n', 1),
]

# The functions flow.c looks up in each DLL.
EXPORTS = {
    'nvflow': ['NvFlowGetOpList'],
    'nvflowext': ['NvFlowGetExtOpList', 'NvFlowGetGridInterface', 'NvFlowGetGridParamsInterface',
                  'NvFlowGetDeviceInterface', 'NvFlowVulkanExternalCreateDeviceManager',
                  'NvFlowVulkanExternalCreateDevice', 'NvFlowVulkanExternalGetTexture',
                  'NvFlowVulkanExternalGetBuffer', 'NvFlowD3D12ExternalCreateDeviceManager',
                  'NvFlowD3D12ExternalCreateDevice', 'NvFlowD3D12ExternalGetTexture',
                  'NvFlowD3D12ExternalGetBuffer'],
}

HEADERS = [
    'nvflow/NvFlow.h',
    'nvflow/NvFlowContext.h',
    'nvflow/NvFlowReflect.h',
    'nvflow/NvFlowTypes.h',
    'nvflow/shaders/NvFlowShaderTypes.h',
    'nvflowext/NvFlowExt.h',
    'nvflowext/NvFlowVulkanExternal.h',
    'nvflowext/NvFlowD3D12External.h',
]


def log(msg):
    print('build_flow: ' + msg, flush=True)


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def run(cmd, cwd=None):
    log(' '.join(cmd))
    subprocess.run(cmd, cwd=cwd, check=True)


def git_head(repo):
    r = subprocess.run(['git', 'rev-parse', 'HEAD'], cwd=repo, capture_output=True, text=True)
    return r.stdout.strip() if r.returncode == 0 else None


def fetch_flow(work):
    """Sparse checkout of flow/ at PHYSX_COMMIT; returns the flow directory."""
    repo = os.path.join(work, 'physx')
    flow = os.path.join(repo, 'flow')
    if os.path.isdir(os.path.join(repo, '.git')) and git_head(repo) == PHYSX_COMMIT:
        return flow
    if os.path.isdir(repo):
        shutil.rmtree(repo)
    run(['git', 'clone', '--filter=blob:none', '--sparse', '--no-checkout', PHYSX_REPO, repo])
    run(['git', 'sparse-checkout', 'set', 'flow'], cwd=repo)
    run(['git', 'checkout', '--quiet', PHYSX_COMMIT], cwd=repo)
    if git_head(repo) != PHYSX_COMMIT:
        sys.exit('build_flow: checkout did not land on ' + PHYSX_COMMIT)
    return flow


def download(work, url, digest, what):
    """`url` into work/dl, kept across runs, its SHA-256 checked against `digest`."""
    archive = os.path.join(work, 'dl', url.rsplit('/', 1)[1])
    os.makedirs(os.path.dirname(archive), exist_ok=True)
    if not os.path.isfile(archive) or sha256(archive) != digest:
        log('downloading ' + url)
        tmp = archive + '.part'
        with urllib.request.urlopen(url) as r, open(tmp, 'wb') as f:
            shutil.copyfileobj(r, f)
        got = sha256(tmp)
        if got != digest:
            os.remove(tmp)
            sys.exit('build_flow: %s archive has SHA-256 %s, expected %s' % (what, got, digest))
        os.replace(tmp, archive)
    return archive


def fetch_slang(work, flow):
    """Download and unpack Slang into flow/external/slang, where Flow looks."""
    if sys.platform not in SLANG:
        sys.exit('build_flow: no Slang release is pinned for ' + sys.platform)
    url, digest = SLANG[sys.platform]
    dst = os.path.join(flow, 'external', 'slang')
    stamp = os.path.join(dst, '.unpacked-' + digest[:16])
    if os.path.isfile(stamp):
        return

    archive = download(work, url, digest, 'Slang')

    log('unpacking Slang')
    if os.path.isdir(dst):
        shutil.rmtree(dst)
    with zipfile.ZipFile(archive) as z:
        for name in z.namelist():
            target = os.path.realpath(os.path.join(dst, name))
            if not target.startswith(os.path.realpath(dst) + os.sep):
                sys.exit('build_flow: Slang archive entry escapes the target: ' + name)
        z.extractall(dst)
    open(stamp, 'w').close()


def patch_source(flow, setup):
    """Copy ADDITIONS and apply PATCHES; a patch already applied is left alone."""
    for src, rel in ADDITIONS:
        dst = os.path.join(flow, rel)
        if not os.path.isfile(dst) or not same_text(os.path.join(setup, src), dst):
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copy2(os.path.join(setup, src), dst)
            log('added ' + rel)

    for rel, patched, original in REVERTS:
        path = os.path.join(flow, rel)
        text = open(path, encoding='utf-8', newline='').read()
        if '\r\n' in text:
            patched, original = patched.replace('\n', '\r\n'), original.replace('\n', '\r\n')
        if patched in text:
            open(path, 'w', encoding='utf-8', newline='').write(text.replace(patched, original))
            log('reverted an old patch of ' + rel)

    for rel, old, new, count in PATCHES:
        path = os.path.join(flow, rel)
        text = open(path, encoding='utf-8', newline='').read()
        if '\r\n' in text:
            old, new = old.replace('\n', '\r\n'), new.replace('\n', '\r\n')
        # Applied already: first, as a patch whose new text holds its old one
        # (EmitterBoxCS's multisampleBound, added after a line it keeps) still
        # finds its old text, and was added again on every run (11-14).
        if text.count(new) == count:
            continue
        if text.count(old) == count:
            open(path, 'w', encoding='utf-8', newline='').write(text.replace(old, new))
            log('patched ' + rel)
        elif text.count(old) or text.count(new) != count:
            sys.exit('build_flow: %s does not look as PATCHES expects; check the patch '
                     'against this Flow version' % rel)


def stale_shaders(flow):
    """Shaders compiled before the D3D12 pass have no X_d3d12.hlsl.h. Flow's
    shader tool only recompiles a shader whose source differs from the copy it
    keeps beside the output (X.hlsl), so remove that copy to make it."""
    gen = os.path.join(flow, '_generated')
    n = 0
    for root, _, files in os.walk(gen):
        for f in files:
            if f.endswith('_vulkan.hlsl.h'):
                base = f[:-len('_vulkan.hlsl.h')]
                copy = os.path.join(root, base + '.hlsl')
                if not os.path.isfile(os.path.join(root, base + '_d3d12.hlsl.h')) and os.path.isfile(copy):
                    os.remove(copy)
                    n += 1
    if n:
        log('%d shaders to compile for D3D12 as well' % n)


def fetch_dxc(work):
    """dxcompiler.dll out of the pinned DXC release, into work/dxc."""
    if sys.platform not in DXC:
        sys.exit('build_flow: no DXC release is pinned for ' + sys.platform)
    url, digest, member = DXC[sys.platform]
    dst = os.path.join(work, 'dxc', digest[:16])
    dll = os.path.join(dst, 'dxcompiler.dll')
    if os.path.isfile(dll):
        return dll

    archive = download(work, url, digest, 'DXC')
    log('unpacking DXC')
    os.makedirs(dst, exist_ok=True)
    with zipfile.ZipFile(archive) as z, z.open(member) as src, open(dll + '.part', 'wb') as out:
        shutil.copyfileobj(src, out)
    os.replace(dll + '.part', dll)
    return dll


def find_dxc(work):
    """dxcompiler.dll from the Vulkan SDK: $VULKAN_SDK, else the newest C:/VulkanSDK/*;
    else the pinned DXC release (fetch_dxc)."""
    roots = []
    if os.environ.get('VULKAN_SDK'):
        roots.append(os.environ['VULKAN_SDK'])
    roots += sorted(glob.glob('C:/VulkanSDK/*'), reverse=True)
    for root in roots:
        dll = os.path.join(root, 'Bin', 'dxcompiler.dll')
        if os.path.isfile(dll):
            return dll
    log('no dxcompiler.dll in a Vulkan SDK: using the pinned DXC release')
    return fetch_dxc(work)


def build(work, flow, setup):
    out = os.path.join(work, 'build')
    dxc = find_dxc(work)
    log('DXC: ' + dxc)
    # Ninja when it and the compiler are both on PATH (a developer prompt);
    # otherwise CMake's default, which is Visual Studio on a Windows runner.
    # Both put the DLLs in the same place (RUNTIME_OUTPUT_DIRECTORY_RELEASE).
    gen = ['-G', 'Ninja'] if shutil.which('ninja') and shutil.which('cl') else ['-A', 'x64']
    run(['cmake', '-S', setup, '-B', out, *gen, '-DCMAKE_BUILD_TYPE=Release',
         '-DFLOW_ROOT=' + flow.replace('\\', '/'), '-DFLOW_DXC=' + dxc.replace('\\', '/')])
    # The shader headers first, in a build of their own: the tool writes them
    # as it goes, unknown to Ninja, which works out what is out of date
    # before it starts - in one build the libraries would keep the old ones.
    run(['cmake', '--build', out, '--config', 'Release', '--parallel',
         '--target', 'nvflow_shaders', 'nvflowext_shaders'])
    run(['cmake', '--build', out, '--config', 'Release', '--parallel'])
    return os.path.join(flow, '_build', 'windows-x86_64' if sys.platform == 'win32' else 'linux-x86_64', 'release')


def check_dll(dll, names):
    import ctypes
    lib = ctypes.CDLL(dll)
    missing = [n for n in names if not hasattr(lib, n)]
    if missing:
        sys.exit('build_flow: %s lacks %s' % (dll, ', '.join(missing)))


def same_text(a, b):
    def norm(p):
        return open(p, 'rb').read().replace(b'\r\n', b'\n')
    return norm(a) == norm(b)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--repo', default='.')
    ap.add_argument('--work', help='work directory (default: <repo>/build-flow)')
    ap.add_argument('--update-headers', action='store_true',
                    help='overwrite extern/flow/include with this version')
    args = ap.parse_args()

    if sys.platform != 'win32':
        sys.exit('build_flow: only the Windows x64 build is set up')

    repo = os.path.abspath(args.repo)
    setup = os.path.join(repo, 'setup', 'flow')
    work = os.path.abspath(args.work or os.path.join(repo, 'build-flow'))
    os.makedirs(work, exist_ok=True)

    flow = fetch_flow(work)
    fetch_slang(work, flow)
    patch_source(flow, setup)
    stale_shaders(flow)
    bindir = build(work, flow, setup)

    for name, exports in EXPORTS.items():
        check_dll(os.path.join(bindir, name + '.dll'), exports)

    inc = os.path.join(repo, 'extern', 'flow', 'include')
    for h in HEADERS:
        src = os.path.join(flow, 'include', h)
        dst = os.path.join(inc, h)
        if os.path.isfile(dst) and not same_text(dst, src) and not args.update_headers:
            sys.exit('build_flow: %s differs from this Flow source; rerun with --update-headers '
                     'if the version bump is intended' % dst)
        if not os.path.isfile(dst) or args.update_headers:
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copy2(src, dst)
    lic = os.path.join(repo, 'extern', 'flow', 'LICENSE.md')
    if not os.path.isfile(lic):
        shutil.copy2(os.path.join(os.path.dirname(flow), 'LICENSE.md'), lic)

    for name in EXPORTS:
        dst = os.path.join(repo, name + '.dll')
        shutil.copy2(os.path.join(bindir, name + '.dll'), dst)
        log('wrote %s (%.1f MB)' % (dst, os.path.getsize(dst) / 1e6))
    return 0


if __name__ == '__main__':
    sys.exit(main())

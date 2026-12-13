/*
Q2RTX addition to the NVIDIA Flow SDK (BSD-3, see extern/flow/LICENSE.md).

What EmitterSphereBatchCS.hlsl takes - see there. Read by the shader and by
EmitterSphere.cpp alike, as shaders/EmitterParams.h is.
*/

#include "NvFlowShaderTypes.h"

struct EmitterSphereBatchCS_Params
{
    NvFlowUint blockIdxOffset;
    NvFlowUint copyPass;
    NvFlowUint pad1;
    float deltaTime;

    NvFlowSparseLevelParams table;
};

struct EmitterSphereBatchCS_InstanceParams
{
    NvFlowFloat4 targetValue;
    NvFlowFloat4 coupleRate;

    NvFlowFloat3 vidxToWorld;
    float radius2;

    NvFlowFloat4x4 worldToLocal;
    NvFlowFloat4x4 localToWorldOld;

    NvFlowFloat3 position;
    float radius;

    float physicsVelocityScale;
    float physicsDeltaTimeInv;
    NvFlowUint multisample;
    float boundReach;

    NvFlowFloat3 boundAxisLength;
    float boundMagnitude;

    // vidxToWorld a second time, for the multisample offsets - see the shader
    NvFlowFloat3 sampleStep;
    float pad2;
};

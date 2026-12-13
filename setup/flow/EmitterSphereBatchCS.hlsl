/*
Q2RTX addition to the NVIDIA Flow SDK (BSD-3, see extern/flow/LICENSE.md).

EVERY SPHERE EMITTER OF A STEP IN TWO PASSES.

Flow's sphere emitter (EmitterSimpleCS) is two dispatches for each emitter:
half the step from the gas into a temporary texture, and the other half from
there back. A rocket's trail is three spheres a puff - smoke, heat, and what
quenches the flame behind it - on the density and on the velocity, so a
rocket is a dozen dispatches a frame, and ten rockets with their blasts were
160: 0.63 ms of a 3.4 ms step, each one a pass over all of the cells of the
blocks its sphere touches, eight coverage samples a cell, for the handful a
sphere 8 units across covers (d3d12_flow_bench fight, 12-13).

This is the same work as one dispatch over the blocks any emitter touches,
each block with the list of the emitters that do (EmitterSphereBatch.inl
makes the lists, as EmitterBox.cpp does for boxes), and a second that copies
what changed back out of the temporary.

THE SAME GAS: a cell takes its emitters in the order Flow ran them, and each
one's two half steps one after the other, as EmitterSimpleCS left them - not
every emitter's first half and then every second, as EmitterBoxCS has it,
which is another answer wherever two spheres overlap, and a trail's always
do. Between the two halves, and after them, the gas went through a 16-bit
float texture, so it does here (f32tof16): without that the second half
starts from digits the texture never held. Which of an emitter's samples of a
cell fall inside its sphere is settled by the same arithmetic; only that most
cells are too far from the surface to need the eight (multisampleBound) is
new.

THE ARITHMETIC IS FLOW'S, OPERATION FOR OPERATION. The compiler is free to
regroup float maths, and where it can see that a cell's centre and the quarter
cell to a sample are both multiples of the one cell size it folds them into a
single product - one rounding where EmitterSimpleCS, which reads the cell size
twice, has two, and a sample a hair from a sphere's surface lands on the other
side. So the offsets are taken from a second copy of the cell size
(sampleStep), which the compiler cannot tell is the first, and what it emits
is then EmitterSimpleCS's (compare the two with dxc -dumpbin after a change
here).

ONE LOOP, ONE WAY OUT OF IT. The copy pass needs only to know that some
emitter covers the cell, and stopped at the first that did: a break out of
the middle of the loop. An NVIDIA driver (5070 Ti, 12-13) ran that shader
wrong - a few cells a step lost what the first pass gave them, or took one
emitter's coverage with the next one's rates - where Microsoft's software
device ran the same bytes right (d3d12_flow_bench, BENCH_WARP=1). So the loop
runs every emitter of the block in both passes, the same coverage code for
both, and the cell is read before it rather than at the first emitter that
covers it: nothing in the loop differs between the threads of a row but which
branch of the coverage they take. Check any change to the control flow here
against the one-by-one path on the hardware (SPHERE_BATCH=0 and cmp).

Not for an emitter that traces the velocity or moves in sub steps, nor for a
texture that is not 16-bit float: those stay with EmitterSimpleCS, in their
place in the order (EmitterSphereBatch.inl).
*/

#include "NvFlowShader.hlsli"

#include "EmitterSphereBatchParams.h"

ConstantBuffer<EmitterSphereBatchCS_Params> gParams;
StructuredBuffer<EmitterSphereBatchCS_InstanceParams> gInstanceParams;

StructuredBuffer<uint> gBlockIdx;
StructuredBuffer<uint2> gRange;
StructuredBuffer<uint> gInstanceId;

StructuredBuffer<uint> gTable;

Texture3D<float4> valueIn;

RWTexture3D<float4> valueOut;

// EmitterSimpleCS's, for an emitter that traces nothing
float computeCoverage(uint instanceIdx, float3 worldPos)
{
    float4 localPos = mul(float4(worldPos, 1.f), gInstanceParams[instanceIdx].worldToLocal);
    localPos.xyz -= gInstanceParams[instanceIdx].position;
    bool radial = dot(localPos.xyz, localPos.xyz) < gInstanceParams[instanceIdx].radius2;
    return (radial ? 1.f : 0.f);
}

// 1 if all eight multisample points of the cell centred at worldPos are in
// the sphere, -1 if none is, 0 if it is too near the surface to say. The
// points are a quarter cell from the centre each way: boundReach is how far
// that is at most once in the sphere's space, and the slack is for what
// rounding does to a transform of coordinates this size (a few parts in ten
// million; this allows a hundred).
int multisampleBound(uint instanceIdx, float3 worldPos)
{
    float4 localPos = mul(float4(worldPos, 1.f), gInstanceParams[instanceIdx].worldToLocal);
    localPos.xyz -= gInstanceParams[instanceIdx].position;
    float dist = length(localPos.xyz);
    float radius = gInstanceParams[instanceIdx].radius;
    float reach = gInstanceParams[instanceIdx].boundReach;
    float slack = 1e-5f * (dot(gInstanceParams[instanceIdx].boundAxisLength, abs(worldPos)) +
        gInstanceParams[instanceIdx].boundMagnitude) + 1e-6f;
    if (dist > radius + reach + slack)
    {
        return -1;
    }
    if (dist + reach + slack < radius)
    {
        return 1;
    }
    return 0;
}

[numthreads(128, 1, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID, uint3 groupID : SV_GroupID)
{
    int3 threadIdx = NvFlowComputeThreadIdx(gParams.table, dispatchThreadID.x);
    uint listIdx = groupID.y + gParams.blockIdxOffset;

    uint blockIdx = gBlockIdx[listIdx];

    int4 location = int4(0, 0, 0, 0);
    if (!NvFlowBlockIdxToLocation(gTable, gParams.table, blockIdx, location))
    {
        return;
    }

    uint2 range = gRange[listIdx];

    int3 vidx = (location.xyz << gParams.table.blockDimBits) + threadIdx;
    float3 vidxf = float3(vidx) + float3(0.5f, 0.5f, 0.5f);

    // the cell as this pass is given it: the gas, or for the copy what the first pass made of it
    float4 value = NvFlowLocalRead4f(valueIn, gTable, gParams.table, blockIdx, threadIdx);
    bool covered = false;

    for (uint rangeIdx = range.x; rangeIdx < range.y; rangeIdx++)
    {
        uint instanceIdx = gInstanceId[rangeIdx];

        float3 worldPos = gInstanceParams[instanceIdx].vidxToWorld * vidxf;

        float coverage = 0.f;
        int bound = gInstanceParams[instanceIdx].multisample != 0u ? multisampleBound(instanceIdx, worldPos) : 0;
        if (bound != 0)
        {
            coverage = bound > 0 ? 1.f : 0.f;
        }
        else if (gInstanceParams[instanceIdx].multisample != 0u)
        {
            float3 sampleStep = gInstanceParams[instanceIdx].sampleStep;
            coverage += 0.125f * computeCoverage(instanceIdx, worldPos + float3(-0.25f, -0.25f, -0.25f) * sampleStep);
            coverage += 0.125f * computeCoverage(instanceIdx, worldPos + float3(+0.25f, -0.25f, -0.25f) * sampleStep);
            coverage += 0.125f * computeCoverage(instanceIdx, worldPos + float3(-0.25f, +0.25f, -0.25f) * sampleStep);
            coverage += 0.125f * computeCoverage(instanceIdx, worldPos + float3(+0.25f, +0.25f, -0.25f) * sampleStep);
            coverage += 0.125f * computeCoverage(instanceIdx, worldPos + float3(-0.25f, -0.25f, +0.25f) * sampleStep);
            coverage += 0.125f * computeCoverage(instanceIdx, worldPos + float3(+0.25f, -0.25f, +0.25f) * sampleStep);
            coverage += 0.125f * computeCoverage(instanceIdx, worldPos + float3(-0.25f, +0.25f, +0.25f) * sampleStep);
            coverage += 0.125f * computeCoverage(instanceIdx, worldPos + float3(+0.25f, +0.25f, +0.25f) * sampleStep);
        }
        else
        {
            coverage = computeCoverage(instanceIdx, worldPos);
        }

        if (coverage > 0.f)
        {
            covered = true;

            // the copy has the first pass's answer already
            if (gParams.copyPass == 0u)
            {
                float4 valueRate = gParams.deltaTime * gInstanceParams[instanceIdx].coupleRate * coverage;
                valueRate = max(float4(0.f, 0.f, 0.f, 0.f), valueRate);
                valueRate = min(float4(1.f, 1.f, 1.f, 1.f), valueRate);

                float4 targetValue = gInstanceParams[instanceIdx].targetValue;
                if (gInstanceParams[instanceIdx].physicsVelocityScale != 0.f)
                {
                    float4 localPos = mul(float4(worldPos, 1.f), gInstanceParams[instanceIdx].worldToLocal);
                    float4 worldOld = mul(localPos, gInstanceParams[instanceIdx].localToWorldOld);
                    float3 physicsVelocity = (worldPos - worldOld.xyz) * gInstanceParams[instanceIdx].physicsDeltaTimeInv;
                    targetValue.xyz += gInstanceParams[instanceIdx].physicsVelocityScale * physicsVelocity;
                }

                // EmitterSimpleCS's two dispatches, the texture between them and after
                value += valueRate * (targetValue - value);
                value = f16tof32(f32tof16(value));
                value += valueRate * (targetValue - value);
                value = f16tof32(f32tof16(value));
            }
        }
    }

    if (covered)
    {
        NvFlowLocalWrite4f(valueOut, gTable, gParams.table, blockIdx, threadIdx, value);
    }
}

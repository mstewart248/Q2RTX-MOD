/*
Q2RTX addition to the NVIDIA Flow SDK (BSD-3, see extern/flow/LICENSE.md).

The CPU half of shaders/EmitterSphereBatchCS.hlsl - read that first. Included
by EmitterSphere.cpp (setup/build_flow.py patches it to), inside its
namespace, after the helpers it shares with EmitterSphere_executeSingleEmitter.

EmitterSphere_execute hands its emitters to EmitterSphereBatch_executeList
instead of running each alone. A RUN is the emitters that can share the pass,
up to the first that cannot: the run goes out as one batch, then that one
alone through EmitterSimpleCS, and the next run starts - so the order Flow
applied them in is kept whatever the mix. An emitter that would have done
nothing (EmitterSphere_executeSingleEmitter's early returns) is in no run and
ends none.

An emitter opts out with a negative traceDeltaTime, which nothing else reads
while numTraceSamples is 0 - a Flow without this file takes no notice of it.
*/

    struct EmitterSphereBatch
    {
        EmitterSphereBatchCS_Pipeline batchCS = {};

        NvFlowUploadBuffer constantBuffer = {};
        NvFlowUploadBuffer instanceBuffer = {};
        NvFlowUploadBuffer blockIdxBuffer = {};
        NvFlowUploadBuffer rangeBuffer = {};
        NvFlowUploadBuffer instanceIdBuffer = {};

        NvFlowArray<NvFlowUint> run;

        NvFlowArray<NvFlowUint> perBlockCount;
        NvFlowArray<NvFlowUint> perBlockIndex;
        NvFlowArray<NvFlowUint2> perBlockInstanceBlockIdx;

        NvFlowArray<NvFlowUint> blockListBlockIdx;
        NvFlowArray<NvFlowUint2> blockListRange;
        NvFlowArray<NvFlowUint> blockListInstanceId;
    };

    void EmitterSphere_executeSingleEmitter(
        EmitterSphere* ptr,
        NvFlowUint emitterIdx,
        const NvFlowEmitterSpherePinsIn* in,
        NvFlowEmitterSpherePinsOut* out,
        NvFlowSparseLevelParams* levelParams,
        NvFlowSparseLevelParams* velocityLevelParams,
        NvFlowSparseTexture* valueTemp,
        const NvFlowEmitterSphereParams* params,
        NvFlowBool32 isVelocity
    );

    EmitterSphereBatch* EmitterSphereBatch_create(NvFlowContextInterface* contextInterface, NvFlowContext* context)
    {
        auto ptr = new EmitterSphereBatch();

        EmitterSphereBatchCS_init(contextInterface, context, &ptr->batchCS);

        NvFlowUploadBuffer_init(contextInterface, context, &ptr->constantBuffer, eNvFlowBufferUsage_constantBuffer, eNvFlowFormat_unknown, 0u);
        NvFlowUploadBuffer_init(contextInterface, context, &ptr->instanceBuffer, eNvFlowBufferUsage_structuredBuffer, eNvFlowFormat_unknown, sizeof(EmitterSphereBatchCS_InstanceParams));
        NvFlowUploadBuffer_init(contextInterface, context, &ptr->blockIdxBuffer, eNvFlowBufferUsage_structuredBuffer, eNvFlowFormat_unknown, sizeof(NvFlowUint));
        NvFlowUploadBuffer_init(contextInterface, context, &ptr->rangeBuffer, eNvFlowBufferUsage_structuredBuffer, eNvFlowFormat_unknown, sizeof(NvFlowUint2));
        NvFlowUploadBuffer_init(contextInterface, context, &ptr->instanceIdBuffer, eNvFlowBufferUsage_structuredBuffer, eNvFlowFormat_unknown, sizeof(NvFlowUint));

        return ptr;
    }

    void EmitterSphereBatch_destroy(NvFlowContext* context, EmitterSphereBatch* ptr)
    {
        NvFlowUploadBuffer_destroy(context, &ptr->constantBuffer);
        NvFlowUploadBuffer_destroy(context, &ptr->instanceBuffer);
        NvFlowUploadBuffer_destroy(context, &ptr->blockIdxBuffer);
        NvFlowUploadBuffer_destroy(context, &ptr->rangeBuffer);
        NvFlowUploadBuffer_destroy(context, &ptr->instanceIdBuffer);

        EmitterSphereBatchCS_destroy(context, &ptr->batchCS);

        delete ptr;
    }

    // EmitterSphere_executeSingleEmitter's early returns: false where it does nothing
    bool EmitterSphereBatch_isActive(
        const NvFlowEmitterSpherePinsIn* in,
        const NvFlowSparseLevelParams* levelParams,
        const NvFlowEmitterSphereParams* params,
        NvFlowBool32 isVelocity
    )
    {
        if (!params->enabled)
        {
            return false;
        }
        if (levelParams->numLocations == 0u)
        {
            return false;
        }
        if (isVelocity)
        {
            if (in->isPostPressure && !params->applyPostPressure)
            {
                return false;
            }
            if (!in->isPostPressure && params->applyPostPressure)
            {
                return false;
            }
        }
        NvFlowUint layerParamIdx = NvFlowSparseParams_layerToLayerParamIdx(&in->value.sparseParams, params->layer, params->level);
        if (layerParamIdx == ~0u)
        {
            return false;
        }
        if (in->value.sparseParams.layers[layerParamIdx].forceDisableEmitters)
        {
            return false;
        }
        if (params->radius <= 0.f)
        {
            return false;
        }
        if (!isVelocity && params->coupleRateTemperature <= 0.f && params->coupleRateFuel <= 0.f && params->coupleRateBurn <= 0.f && params->coupleRateSmoke <= 0.f)
        {
            return false;
        }
        if (isVelocity && params->coupleRateVelocity <= 0.f && params->coupleRateDivergence <= 0.f)
        {
            return false;
        }
        return true;
    }

    // What EmitterSphereBatchCS.hlsl does of EmitterSimpleCS, and where it has the texture's rounding right
    bool EmitterSphereBatch_canBatch(const NvFlowEmitterSpherePinsIn* in, const NvFlowEmitterSphereParams* params)
    {
        return in->value.format == eNvFlowFormat_r16g16b16a16_float &&
            EmitterSphere_clampSubSteps(params->numSubSteps) == 1u &&
            params->numTraceSamples == 0u &&
            params->traceDeltaTime >= 0.f;
    }

    void EmitterSphereBatch_executeRun(
        EmitterSphere* sphere,
        const NvFlowEmitterSpherePinsIn* in,
        NvFlowEmitterSpherePinsOut* out,
        NvFlowSparseLevelParams* levelParams,
        NvFlowSparseTexture* valueTemp,
        const NvFlowEmitterSphereParams*const* paramDatas,
        NvFlowBool32 isVelocity
    )
    {
        using namespace NvFlowMath;

        EmitterSphereBatch* ptr = sphere->batch;

        NvFlowUint64 instanceCount = ptr->run.size;
        if (instanceCount == 0u)
        {
            return;
        }

        const NvFlowSparseParams* sparseParams = &in->value.sparseParams;

        ptr->perBlockInstanceBlockIdx.size = 0u;

        ptr->perBlockCount.reserve(sparseParams->locationCount);
        ptr->perBlockCount.size = sparseParams->locationCount;
        ptr->perBlockIndex.reserve(sparseParams->locationCount);
        ptr->perBlockIndex.size = sparseParams->locationCount;
        for (NvFlowUint64 idx = 0u; idx < ptr->perBlockCount.size; idx++)
        {
            ptr->perBlockCount[idx] = 0u;
            ptr->perBlockIndex[idx] = 0u;
        }

        auto mappedInstances = (EmitterSphereBatchCS_InstanceParams*)NvFlowUploadBuffer_map(in->context, &ptr->instanceBuffer, instanceCount * sizeof(EmitterSphereBatchCS_InstanceParams));
        for (NvFlowUint64 instanceIdx = 0u; instanceIdx < instanceCount; instanceIdx++)
        {
            auto mapped = mappedInstances + instanceIdx;

            NvFlowUint emitterIdx = ptr->run[instanceIdx];
            const NvFlowEmitterSphereParams* params = paramDatas[emitterIdx];

            // all as EmitterSphere_executeSingleEmitter has it, for its one sub step

            NvFlowUint layerParamIdx = NvFlowSparseParams_layerToLayerParamIdx(&in->value.sparseParams, params->layer, params->level);
            const NvFlowSparseLayerParams* layerParams = &in->value.sparseParams.layers[layerParamIdx];

            NvFlowFloat3 blockSizeWorld = layerParams->blockSizeWorld;

            NvFlowFloat3 vidxToWorld = {
                blockSizeWorld.x / float(levelParams->blockDimLessOne.x + 1u),
                blockSizeWorld.y / float(levelParams->blockDimLessOne.y + 1u),
                blockSizeWorld.z / float(levelParams->blockDimLessOne.z + 1u)
            };

            float radius = params->radius;
            float radius2 = radius * radius;

            NvFlowFloat4x4 localToWorld = EmitterSphere_getLocalToWorld(params);
            NvFlowFloat4x4 oldLocalToWorld = localToWorld;
            if (emitterIdx < sphere->oldLocalToWorlds.size)
            {
                oldLocalToWorld = sphere->oldLocalToWorlds[emitterIdx];
            }

            NvFlowInt4 locationMin = {};
            NvFlowInt4 locationMax = {};
            EmitterSphere_computeFootprint(&locationMin, &locationMax, params, layerParams, oldLocalToWorld, localToWorld, false);

            if (isVelocity)
            {
                NvFlowFloat3 velocity = EmitterSphere_getVelocity(params);
                mapped->targetValue = NvFlowFloat4{
                    velocity.x,
                    velocity.y,
                    velocity.z,
                    params->divergence
                };
                mapped->coupleRate = NvFlowFloat4{
                    params->coupleRateVelocity,
                    params->coupleRateVelocity,
                    params->coupleRateVelocity,
                    params->coupleRateDivergence
                };
            }
            else
            {
                mapped->targetValue = NvFlowFloat4{
                    params->temperature,
                    params->fuel,
                    params->burn,
                    params->smoke
                };
                mapped->coupleRate = NvFlowFloat4{
                    params->coupleRateTemperature,
                    params->coupleRateFuel,
                    params->coupleRateBurn,
                    params->coupleRateSmoke
                };
            }

            mapped->vidxToWorld = vidxToWorld;
            mapped->sampleStep = vidxToWorld;
            mapped->pad2 = 0.f;
            mapped->radius2 = radius2;

            NvFlowFloat4x4 localToWorldInterp = EmitterSphere_matrixInterpolate(oldLocalToWorld, localToWorld, 1.f);
            NvFlowFloat4x4 oldLocalToWorldInterp = EmitterSphere_matrixInterpolate(oldLocalToWorld, localToWorld, 0.f);
            NvFlowFloat4x4 worldToLocal = matrixInverse(localToWorldInterp);

            mapped->worldToLocal = matrixTranspose(worldToLocal);
            mapped->localToWorldOld = matrixTranspose(oldLocalToWorldInterp);

            NvFlowFloat3 position = EmitterSphere_getPosition(params);

            mapped->position = position;
            mapped->radius = radius;

            mapped->physicsVelocityScale = isVelocity ? params->physicsVelocityScale : 0.f;
            mapped->physicsDeltaTimeInv = 1.f / (in->deltaTime);
            mapped->multisample = params->multisample;

            // multisampleBound: a world axis in the sphere's space is a row of worldToLocal
            NvFlowFloat3 axisLength = {
                sqrtf(worldToLocal.x.x * worldToLocal.x.x + worldToLocal.x.y * worldToLocal.x.y + worldToLocal.x.z * worldToLocal.x.z),
                sqrtf(worldToLocal.y.x * worldToLocal.y.x + worldToLocal.y.y * worldToLocal.y.y + worldToLocal.y.z * worldToLocal.y.z),
                sqrtf(worldToLocal.z.x * worldToLocal.z.x + worldToLocal.z.y * worldToLocal.z.y + worldToLocal.z.z * worldToLocal.z.z)
            };
            float reach = 0.25f * (axisLength.x * vidxToWorld.x + axisLength.y * vidxToWorld.y + axisLength.z * vidxToWorld.z);

            mapped->boundReach = reach;
            mapped->boundAxisLength = NvFlowFloat3{ 1.75f * axisLength.x, 1.75f * axisLength.y, 1.75f * axisLength.z };
            mapped->boundMagnitude =
                fabsf(worldToLocal.w.x) + fabsf(worldToLocal.w.y) + fabsf(worldToLocal.w.z) +
                fabsf(position.x) + fabsf(position.y) + fabsf(position.z) +
                radius + reach;

            // the blocks it touches, each to have it in its list

            NvFlowUint64 totalLocations = (NvFlowUint64)(locationMax.x - locationMin.x) * (NvFlowUint64)(locationMax.y - locationMin.y) * (NvFlowUint64)(locationMax.z - locationMin.z);
            NvFlowUint numLocations = sparseParams->levels[0u].numLocations;
            if (locationMax.x <= locationMin.x || locationMax.y <= locationMin.y || locationMax.z <= locationMin.z)
            {
                continue;
            }
            if (totalLocations > (NvFlowUint64)numLocations)
            {
                for (NvFlowUint blockIdx = 0u; blockIdx < sparseParams->locationCount; blockIdx++)
                {
                    NvFlowInt4 location = sparseParams->locations[blockIdx];
                    if (location.x >= locationMin.x && location.x < locationMax.x &&
                        location.y >= locationMin.y && location.y < locationMax.y &&
                        location.z >= locationMin.z && location.z < locationMax.z &&
                        location.w == locationMin.w)
                    {
                        ptr->perBlockCount[blockIdx]++;
                        ptr->perBlockInstanceBlockIdx.pushBack(NvFlowUint2{ (NvFlowUint)instanceIdx, blockIdx });
                    }
                }
            }
            else
            {
                for (int k = locationMin.z; k < locationMax.z; k++)
                {
                    for (int j = locationMin.y; j < locationMax.y; j++)
                    {
                        for (int i = locationMin.x; i < locationMax.x; i++)
                        {
                            NvFlowInt4 location = { i, j, k, locationMin.w };
                            NvFlowUint blockIdx = NvFlowSparseParams_locationToBlockIdx(sparseParams, location);
                            if (blockIdx != ~0u)
                            {
                                ptr->perBlockCount[blockIdx]++;
                                ptr->perBlockInstanceBlockIdx.pushBack(NvFlowUint2{ (NvFlowUint)instanceIdx, blockIdx });
                            }
                        }
                    }
                }
            }
        }
        NvFlowBufferTransient* instanceTransient = NvFlowUploadBuffer_unmap(in->context, &ptr->instanceBuffer);

        // none of them in a block there is
        if (ptr->perBlockInstanceBlockIdx.size == 0u)
        {
            return;
        }

        // a block's emitters together, in their order: count, scan, scatter (EmitterBox.cpp's)
        ptr->blockListBlockIdx.size = 0u;
        ptr->blockListRange.size = 0u;
        NvFlowUint perBlockScan = 0u;
        for (NvFlowUint64 blockIdx = 0u; blockIdx < ptr->perBlockCount.size; blockIdx++)
        {
            NvFlowUint perBlockCount = ptr->perBlockCount[blockIdx];
            ptr->perBlockIndex[blockIdx] = perBlockScan;
            if (perBlockCount > 0u)
            {
                ptr->blockListBlockIdx.pushBack((NvFlowUint)blockIdx);
                ptr->blockListRange.pushBack(NvFlowUint2{ perBlockScan, perBlockScan + perBlockCount });
            }
            perBlockScan += perBlockCount;
        }
        ptr->blockListInstanceId.size = 0u;
        ptr->blockListInstanceId.reserve(ptr->perBlockInstanceBlockIdx.size);
        ptr->blockListInstanceId.size = ptr->perBlockInstanceBlockIdx.size;
        for (NvFlowUint64 idx = 0u; idx < ptr->perBlockInstanceBlockIdx.size; idx++)
        {
            NvFlowUint2 instanceBlockIdx = ptr->perBlockInstanceBlockIdx[idx];
            NvFlowUint writeIdx = ptr->perBlockIndex[instanceBlockIdx.y];
            ptr->perBlockIndex[instanceBlockIdx.y]++;
            ptr->blockListInstanceId[writeIdx] = instanceBlockIdx.x;
        }

        auto mappedBlockIdx = (NvFlowUint*)NvFlowUploadBuffer_map(in->context, &ptr->blockIdxBuffer, ptr->blockListBlockIdx.size * sizeof(NvFlowUint));
        for (NvFlowUint64 idx = 0u; idx < ptr->blockListBlockIdx.size; idx++)
        {
            mappedBlockIdx[idx] = ptr->blockListBlockIdx[idx];
        }
        NvFlowBufferTransient* blockIdxTransient = NvFlowUploadBuffer_unmap(in->context, &ptr->blockIdxBuffer);
        auto mappedRange = (NvFlowUint2*)NvFlowUploadBuffer_map(in->context, &ptr->rangeBuffer, ptr->blockListRange.size * sizeof(NvFlowUint2));
        for (NvFlowUint64 idx = 0u; idx < ptr->blockListRange.size; idx++)
        {
            mappedRange[idx] = ptr->blockListRange[idx];
        }
        NvFlowBufferTransient* rangeTransient = NvFlowUploadBuffer_unmap(in->context, &ptr->rangeBuffer);
        auto mappedInstanceId = (NvFlowUint*)NvFlowUploadBuffer_map(in->context, &ptr->instanceIdBuffer, ptr->blockListInstanceId.size * sizeof(NvFlowUint));
        for (NvFlowUint64 idx = 0u; idx < ptr->blockListInstanceId.size; idx++)
        {
            mappedInstanceId[idx] = ptr->blockListInstanceId[idx];
        }
        NvFlowBufferTransient* instanceIdTransient = NvFlowUploadBuffer_unmap(in->context, &ptr->instanceIdBuffer);

        NvFlowDispatchBatches batches;
        NvFlowDispatchBatches_init(&batches, (NvFlowUint)ptr->blockListBlockIdx.size);

        // into the temporary, then what that wrote back out of it
        for (NvFlowUint passIdx = 0u; passIdx < 2u; passIdx++)
        {
            for (NvFlowUint64 batchIdx = 0u; batchIdx < batches.size; batchIdx++)
            {
                auto mapped = (EmitterSphereBatchCS_Params*)NvFlowUploadBuffer_map(in->context, &ptr->constantBuffer, sizeof(EmitterSphereBatchCS_Params));

                mapped->blockIdxOffset = batches[batchIdx].blockIdxOffset;
                mapped->copyPass = passIdx;
                mapped->pad1 = 0u;
                mapped->deltaTime = 0.5f * in->deltaTime;

                mapped->table = *levelParams;

                NvFlowBufferTransient* constantTransient = NvFlowUploadBuffer_unmap(in->context, &ptr->constantBuffer);

                EmitterSphereBatchCS_PassParams passParams = {};
                passParams.gParams = constantTransient;
                passParams.gInstanceParams = instanceTransient;
                passParams.gBlockIdx = blockIdxTransient;
                passParams.gRange = rangeTransient;
                passParams.gInstanceId = instanceIdTransient;
                passParams.gTable = in->value.sparseBuffer;
                passParams.valueIn = passIdx == 0u ? in->value.textureTransient : valueTemp->textureTransient;
                passParams.valueOut = passIdx == 0u ? valueTemp->textureTransient : out->value.textureTransient;

                NvFlowUint3 gridDim = {};
                gridDim.x = (levelParams->threadsPerBlock + 127u) / 128u;
                gridDim.y = batches[batchIdx].blockCount;
                gridDim.z = 1u;

                EmitterSphereBatchCS_addPassCompute(in->context, &ptr->batchCS, gridDim, &passParams);
            }
        }
    }

    void EmitterSphereBatch_executeList(
        EmitterSphere* sphere,
        const NvFlowEmitterSpherePinsIn* in,
        NvFlowEmitterSpherePinsOut* out,
        NvFlowSparseLevelParams* levelParams,
        NvFlowSparseLevelParams* velocityLevelParams,
        NvFlowSparseTexture* valueTemp,
        const NvFlowEmitterSphereParams*const* paramDatas,
        NvFlowUint64 paramCount,
        NvFlowBool32 isVelocity
    )
    {
        EmitterSphereBatch* ptr = sphere->batch;

        ptr->run.size = 0u;
        for (NvFlowUint64 paramIdx = 0u; paramIdx < paramCount; paramIdx++)
        {
            NvFlowUint emitterIdx = (NvFlowUint)paramIdx;
            const NvFlowEmitterSphereParams* params = paramDatas[emitterIdx];
            if (!EmitterSphereBatch_isActive(in, levelParams, params, isVelocity))
            {
                continue;
            }
            if (EmitterSphereBatch_canBatch(in, params))
            {
                ptr->run.pushBack(emitterIdx);
                continue;
            }
            EmitterSphereBatch_executeRun(sphere, in, out, levelParams, valueTemp, paramDatas, isVelocity);
            ptr->run.size = 0u;
            EmitterSphere_executeSingleEmitter(sphere, emitterIdx, in, out, levelParams, velocityLevelParams, valueTemp, params, isVelocity);
        }
        EmitterSphereBatch_executeRun(sphere, in, out, levelParams, valueTemp, paramDatas, isVelocity);
        ptr->run.size = 0u;
    }

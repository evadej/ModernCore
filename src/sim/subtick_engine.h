// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#pragma once

#include <stdint.h>

namespace mc::sim {

// Built-in high-tickrate subtick engine with two modes:
// 1. Downsample Subtick (SimHz > MaxFps > 0, e.g. /mc tick 300 + /mc fps 150): paces Sim at SimHz and Render at MaxFps.
// 2. PedTick Subtick (/mc pedtick N, default 100 Hz; alias /mc cbug): decouples local player physics (running,
//    jumping, shooting/+C, driving) at PedTick Hz while keeping world renders at SimHz (e.g. 20 Hz) and
//    D3D11Presenter running uncapped True-3D Replay in parallel.
bool InstallSubtickEngine(bool nativeD3D9 = false);
void ShutdownSubtickEngine();

// True while SubtickEngine is actively pacing Sim ticks (DecoupledLoop defers pacing to it).
bool IsSubtickEngineActive();

// True ONLY in Downsample Subtick mode (SimHz > MaxFps > 0), where Presenter presents 1:1 without Replay.
// False in PedTick Subtick mode so Presenter keeps True-3D Replay active at uncapped FPS!
bool IsSubtickDownsampleActive();

// Actual render-submission rate (Hz) while SubtickEngine is active, or 0 if inactive.
uint32_t GetSubtickRenderHz();
// Actual local physics subtick target rate (Hz) while SubtickEngine is active, or 0 if inactive.
uint32_t GetSubtickTargetHz();

// True while RunSimOnlyIdle() (PedTick subtick) is executing on SimThread.
bool IsInSimOnlyTick();

// Returns and resets QPC ticks spent sleeping in PacerWaitUntil() since the last full origIdle().
int64_t ConsumeSubtickPaceSleepQpc();

// Seamless Subtick -> origIdle exit handoff (called by PublishSimViewToCamera before SubmitSlot).
bool IsSubtickExiting();
bool ConsumeSubtickExit();
void FinishSubtickExit();

} // namespace mc::sim

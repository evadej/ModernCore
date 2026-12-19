// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#include "camera_1000hz.h"
#include "camera_debug.h"
#include "raw_input_thread.h"
#include "../retained/local_live_pose.h"
#include "../core/config.h"
#include "../core/debug_diag.h"
#include "../core/debug_session.h"
#include "../core/debug_session_cam_deep.h"
#include "../core/gta_addrs.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/rw_types.h"
#include "../core/samp_detect.h"
#include "../core/sentinel.h"
#include "../sim/subtick_engine.h"

#include <algorithm>
#include <math.h>
#include <string.h>
#include <windows.h>

namespace mc::input {

namespace {

// Verified CCamera (0xB6F028) & CCam (stride 0x238) offsets from gtasa-pc-matching/src/Game/Core/Camera.h.
constexpr uintptr_t kOffJustSwitched = 0x02Au, kOffWideScreenOn = 0x03Du, kOffTransitionState = 0x058u, kOffActiveCam = 0x059u;
constexpr uintptr_t kOffCamsArray = 0x174u, kCamStride = 0x238u, kOffVectorTrackScript = 0xC8Cu, kOffVectorMoveScript = 0xCECu;
constexpr uintptr_t kCamOffMode = 0x00Cu, kCamOffFov = 0x0B4u, kCamOffTargetEntity = 0x21Cu;
constexpr uintptr_t kPlaceableOffSimplePos = 0x004u, kPlaceableOffMatrixPtr = 0x014u, kEntityOffRwObject = 0x018u, kMatrixOffPos = 0x030u;
constexpr float kPi = 3.14159265358979323846f, kTwoPi = 6.28318530717958647692f;

struct CamProbeState {
	bool        valid           = false;
	bool        cutsceneBlocked = false;
	bool        justSwitched    = false;
	bool        inTransition    = false;
	bool        hasTargetPos    = false;
	uint8_t     menuActive      = 0;
	uint8_t     activeCam       = 0;
	int16_t     mode            = 0;
	int16_t     cam0Mode        = 0;
	int16_t     cam1Mode        = 0;
	float       fov                 = 70.0f;
	float       transMouseGain      = 1.0f;
	float       transMouseGainPitch = 1.0f;
	const void *targetEnt       = nullptr;
	const void *targetRoot      = nullptr;
	float       targetPos[3]    = {};
	float       ccamPos[3]      = {};
	float       camSrcPos[3]    = {};
	float       dTgtMat         = 0.0f;
	float       pivotZ          = 0.0f;
	bool        hasCcamPos      = false;
};

// SEH-guarded read of CCamera + CCam::CamTargetEntity position (prefers RwFrame::root->ltm.pos so Camera1000Hz
// and MotionTracker share bit-identical coordinates for 100% camera <-> ped/vehicle phase lock).
void ProbeGtaCameraState(CamProbeState &out, float nextStepMs)
{
	__try {
		out.menuActive = *reinterpret_cast<const uint8_t *>(gta::kFrontEndMenuActive);
		const uint8_t *camBase = reinterpret_cast<const uint8_t *>(gta::kTheCamera);
		const uint8_t active = camBase[kOffActiveCam];
		if (active >= 3u)
			return;
		const uint8_t *cam = camBase + kOffCamsArray + active * kCamStride;
		out.activeCam       = active;
		out.mode            = *reinterpret_cast<const int16_t *>(cam + kCamOffMode);
		out.cam0Mode        = *reinterpret_cast<const int16_t *>(camBase + kOffCamsArray + kCamOffMode);
		out.cam1Mode        = *reinterpret_cast<const int16_t *>(camBase + kOffCamsArray + kCamStride + kCamOffMode);
		out.fov             = *reinterpret_cast<const float *>(cam + kCamOffFov);
		out.justSwitched    = (camBase[kOffJustSwitched] != 0);
		out.inTransition    = (camBase[kOffTransitionState] != 0);
		out.transMouseGain  = Camera1000Hz::ComputeTransitionMouseGain(camBase, cam, nextStepMs, &out.transMouseGainPitch);
		out.cutsceneBlocked =
			(camBase[kOffWideScreenOn]      != 0) ||
			(camBase[kOffVectorTrackScript] != 0) ||
			(camBase[kOffVectorMoveScript]  != 0);
		if (!isfinite(out.fov) || out.fov < 1.0f || out.fov > 170.0f) out.fov = 70.0f;

		const float *ccP = reinterpret_cast<const float *>(camBase + 0x9A4u);
		const float *srP = reinterpret_cast<const float *>(cam + 0x19Cu);
		if (isfinite(ccP[0]) && isfinite(ccP[1]) && isfinite(ccP[2]) && isfinite(srP[0]) && isfinite(srP[1]) && isfinite(srP[2])) {
			memcpy(out.ccamPos, ccP, 12); memcpy(out.camSrcPos, srP, 12); out.hasCcamPos = true;
		}
		const uint8_t *ent = *reinterpret_cast<const uint8_t *const *>(cam + kCamOffTargetEntity);
		out.targetEnt = ent;
		if (ent && reinterpret_cast<uintptr_t>(ent) >= 0x10000u) {
			const float *p = nullptr, *mp = nullptr;
			const auto *rwObj = *reinterpret_cast<const rw::RwObject *const *>(ent + kEntityOffRwObject);
			if (rwObj && reinterpret_cast<uintptr_t>(rwObj) >= 0x10000u && rwObj->parent && reinterpret_cast<uintptr_t>(rwObj->parent) >= 0x10000u) {
				const auto *fr = static_cast<const rw::RwFrame *>(rwObj->parent);
				const auto *root = (fr->root && reinterpret_cast<uintptr_t>(fr->root) >= 0x10000u) ? fr->root : fr;
				out.targetRoot = root;
				p = ((root->object.privateFlags & 0x03u) != 0u) ? &root->modelling.pos.x : &root->ltm.pos.x;
			}
			const uint8_t *mat = *reinterpret_cast<const uint8_t *const *>(ent + kPlaceableOffMatrixPtr);
			mp = (mat && reinterpret_cast<uintptr_t>(mat) >= 0x10000u) ? reinterpret_cast<const float *>(mat + kMatrixOffPos) : reinterpret_cast<const float *>(ent + kPlaceableOffSimplePos);
			if (!p) p = mp;
			if (p && isfinite(p[0]) && isfinite(p[1]) && isfinite(p[2])) {
				out.targetPos[0] = p[0]; out.targetPos[1] = p[1]; out.targetPos[2] = p[2]; out.hasTargetPos = true;
				const float *tf = reinterpret_cast<const float *>(cam + 0x148u);
				if (isfinite(tf[2])) out.pivotZ = (std::clamp)(tf[2] - p[2], -1.5f, 2.5f);
				if (mp && mp != p && isfinite(mp[0]) && isfinite(mp[1]) && isfinite(mp[2])) {
					const float dx = p[0] - mp[0], dy = p[1] - mp[1], dz = p[2] - mp[2];
					out.dTgtMat = sqrtf(dx * dx + dy * dy + dz * dz);
				}
			}
		}
		out.valid = true;
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		out.valid        = false;
		out.hasTargetPos = false;
	}
}

struct GtaMouseState {
	uint8_t lmb;
	uint8_t rmb;
	uint8_t mmb;
	uint8_t wheelUp;
	uint8_t wheelDown;
	uint8_t bmx1;
	uint8_t bmx2;
	uint8_t pad;
	float   z;
	float   x;
	float   y;
};

using PadUpdateMouseFn = void(__fastcall *)(void *padThis, void *edx);

PadUpdateMouseFn g_origPadUpdateMouse = nullptr;
bool g_nativeButtons = false; // [SimThread]
constexpr uint8_t kExpPadUpd[6] = { 0x83, 0xEC, 0x18, 0x55, 0x8B, 0xE9 };
volatile long   *g_pSimTickId         = nullptr;
volatile long   *g_pLastMouseTickId   = nullptr;

void __fastcall hkPadUpdateMouse(void *padThis, void *edx)
{
	if (g_pSimTickId && g_pLastMouseTickId)
		InterlockedExchange(g_pLastMouseTickId, InterlockedCompareExchange(g_pSimTickId, 0, 0));

	g_origPadUpdateMouse(padThis, edx);
	if (!g_nativeButtons) {
		Camera1000Hz::Instance().OnPadUpdateMouse();
		return;
	}
	// No PublishSimView on native D3D9. Consume clicks here without accumulating camera deltas.
	auto &raw = RawInputThread::Instance();
	if (!raw.IsRunning()) return;
	int32_t x = 0, y = 0;
	uint32_t buttons = 0;
	raw.DrainSimMouse(x, y, buttons);
	raw.ConsumeClickWatermark(x, y);
	if (!buttons || !raw.IsGameFocused() || raw.IsAnyCursorVisible() || mc::IsGtaInputLocked()) return;
	auto *ms = reinterpret_cast<GtaMouseState *>(gta::kNewMouseState);
	if ((buttons & RawInputThread::kBtnLmb) && !ms->lmb) ms->lmb = 255;
	if ((buttons & RawInputThread::kBtnRmb) && !ms->rmb) ms->rmb = 255;
	if ((buttons & RawInputThread::kBtnMmb) && !ms->mmb) ms->mmb = 255;
}

float WrapPi(float a) { if (!isfinite(a)) return 0.0f; while (a > kPi) a -= kTwoPi; while (a < -kPi) a += kTwoPi; return a; }
inline float Fin0(float v) { return isfinite(v) ? v : 0.0f; }
inline bool IsFinite3(const float v[3]) { return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]); }
inline bool IsFiniteMat4(const D3DMATRIX &m) { const float *f = &m._11; for (int i = 0; i < 16; ++i) if (!isfinite(f[i])) return false; return true; }

void Vec3Normalize(float v[3])
{
	const float len = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	if (len > 1e-6f) { const float inv = 1.0f / len; v[0] *= inv; v[1] *= inv; v[2] *= inv; }
}

void Vec3Cross(const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

float Vec3Dot(const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// Exact World-Z spherical decomposition: guarantees 0.0 vertical drift and 0.0 roll wobble on horizontal yaw rotation.
void DecomposeViewBasis(const float c0[3], const float c1[3], const float c2[3],
                        float &outYaw, float &outPitch, float &outRoll, bool &outFlipRight)
{
	const float horiz = sqrtf(c2[0] * c2[0] + c2[1] * c2[1]);
	outPitch = atan2f(c2[2], horiz);
	if (horiz > 1e-5f) {
		outYaw = atan2f(c2[1], c2[0]);
	} else {
		// Near straight-up/down zenith fallback: derive yaw from screen right vector.
		outYaw = atan2f(-c0[0], c0[1]);
	}
	const float sy = sinf(outYaw), cy = cosf(outYaw);
	const float right0[3] = { sy, -cy, 0.0f };
	float up0[3];
	Vec3Cross(right0, c2, up0);
	Vec3Normalize(up0);

	outRoll = atan2f(Vec3Dot(c1, right0), Vec3Dot(c1, up0));
	// Check whether original c0 aligns with +right0 or -right0 (handedness).
	const float cr = cosf(outRoll), sr = sinf(outRoll);
	const float rExpected[3] = {
		cr * right0[0] - sr * up0[0],
		cr * right0[1] - sr * up0[1],
		cr * right0[2] - sr * up0[2]
	};
	outFlipRight = (Vec3Dot(c0, rExpected) < 0.0f);
}

void ReconstructViewBasis(float cy, float sy, float pitch, float roll, bool flipRight,
                          float outRight[3], float outUp[3], float outAt[3])
{
	const float cp = cosf(pitch), sp = sinf(pitch);
	outAt[0] = cp * cy;
	outAt[1] = cp * sy;
	outAt[2] = sp;

	const float right0[3] = { sy, -cy, 0.0f };
	const float up0[3]    = { -sp * cy, -sp * sy, cp };

	if (fabsf(roll) < 1e-6f) {
		const float sgn = flipRight ? -1.0f : 1.0f;
		outRight[0] = sgn * right0[0]; outRight[1] = sgn * right0[1]; outRight[2] = sgn * right0[2];
		outUp[0] = up0[0]; outUp[1] = up0[1]; outUp[2] = up0[2];
		return;
	}
	const float cr = cosf(roll), sr = sinf(roll), sgn = flipRight ? -1.0f : 1.0f;
	outRight[0] = sgn * (cr * right0[0] - sr * up0[0]);
	outRight[1] = sgn * (cr * right0[1] - sr * up0[1]);
	outRight[2] = sgn * (cr * right0[2] - sr * up0[2]);
	outUp[0] = sr * right0[0] + cr * up0[0];
	outUp[1] = sr * right0[1] + cr * up0[1];
	outUp[2] = sr * right0[2] + cr * up0[2];
}

void WorldOffsetToYawLocal(const float worldOff[3], float yaw, float outLocal[3])
{
	const float cy = cosf(yaw), sy = sinf(yaw);
	// Local frame: +X = horizontal forward (cy, sy, 0), +Y = horizontal left (-sy, cy, 0), +Z = world up (0, 0, 1).
	outLocal[0] =  worldOff[0] * cy + worldOff[1] * sy;
	outLocal[1] = -worldOff[0] * sy + worldOff[1] * cy;
	outLocal[2] =  worldOff[2];
}

void YawLocalToWorldOffset(const float localOff[3], float cy, float sy, float outWorld[3])
{
	outWorld[0] = localOff[0] * cy - localOff[1] * sy;
	outWorld[1] = localOff[0] * sy + localOff[1] * cy;
	outWorld[2] = localOff[2];
}

void BuildViewMatrix(const float pos[3], const float right[3], const float up[3], const float at[3], D3DMATRIX &m)
{
	m._11 = right[0]; m._12 = up[0]; m._13 = at[0]; m._14 = 0.0f;
	m._21 = right[1]; m._22 = up[1]; m._23 = at[1]; m._24 = 0.0f;
	m._31 = right[2]; m._32 = up[2]; m._33 = at[2]; m._34 = 0.0f;
	m._41 = -static_cast<float>(static_cast<double>(pos[0]) * right[0] + static_cast<double>(pos[1]) * right[1] + static_cast<double>(pos[2]) * right[2]);
	m._42 = -static_cast<float>(static_cast<double>(pos[0]) * up[0]    + static_cast<double>(pos[1]) * up[1]    + static_cast<double>(pos[2]) * up[2]);
	m._43 = -static_cast<float>(static_cast<double>(pos[0]) * at[0]    + static_cast<double>(pos[1]) * at[1]    + static_cast<double>(pos[2]) * at[2]); m._44 = 1.0f;
}

void GetModePitchLimits(int16_t mode, float currPitch, float &minPit, float &maxPit)
{
	if (mode == 4) { minPit = -1.35f; maxPit = 0.65f; }
	else if (mode == 3 || mode == 18 || mode == 22) { minPit = -0.85f; maxPit = 0.65f; }
	else { minPit = -1.45f; maxPit = 1.45f; }
	if (currPitch < minPit) minPit = currPitch; if (currPitch > maxPit) maxPit = currPitch;
}

} // namespace

Camera1000Hz &Camera1000Hz::Instance()
{
	static Camera1000Hz s_inst;
	return s_inst;
}

bool Camera1000Hz::InstallNativeButtons()
{
	if (!g_cfg.rawInput1000Hz || !IsGta10US()) return false;
	g_nativeButtons = true;
	return m_installed || PatchTrampoline(gta::kPadUpdateMouse, sizeof(kExpPadUpd), kExpPadUpd,
	                                    reinterpret_cast<void *>(&hkPadUpdateMouse), reinterpret_cast<void **>(&g_origPadUpdateMouse));
}

bool Camera1000Hz::Install()
{
	if (m_installed) {
		m_cacheGen.fetch_add(1u, std::memory_order_release);
		return false;
	}
	if (!g_cfg.rawInput1000Hz || !IsGta10US() ||
	    SentinelLevel() < DegradeLevel::kL4UniversalUltra) {
		return false;
	}

	g_pSimTickId       = &m_simTickId;
	g_pLastMouseTickId = &m_lastMouseTickId;

	// Patch CopyCameraMatrixToRWCam rotation/translation deadzone clamps (0x8CCC78/7C: 0.00001f -> 0.0f).
	const float zero = 0.0f;
	PatchBytes(gta::kCamClampRot,   nullptr, &zero, 4);
	PatchBytes(gta::kCamClampTrans, nullptr, &zero, 4);

	m_yPatchedToX = false;
	const uint8_t *scan = reinterpret_cast<const uint8_t *>(0x00522240u);
	if (IsReadableRange(scan, 0x600)) {
		bool sawVert = false, sawHorz = false;
		for (size_t i = 0; i + 4 < 0x600; ++i) {
			uint32_t imm = 0;
			memcpy(&imm, scan + i, 4);
			if (imm == static_cast<uint32_t>(gta::kMouseAccelVert)) sawVert = true;
			if (imm == static_cast<uint32_t>(gta::kMouseAccelHorz)) sawHorz = true;
		}
		if (sawHorz && !sawVert)
			m_yPatchedToX = true;
	}

	static constexpr uint8_t kExpPsMouse[5] = { 0xE8, 0xB4, 0x7A, 0x20, 0x00 };
	uint8_t curPs[5]{};
	m_vanillaDInputMouse = SafeReadBytes(reinterpret_cast<const void *>(0x53F417u), curPs, 5) && memcmp(curPs, kExpPsMouse, 5) == 0;
	m_verifiedRawParityX = m_vanillaDInputMouse; m_verifiedRawParityY = m_vanillaDInputMouse; m_rawParityYSign = m_vanillaDInputMouse ? 1 : 0;
	const bool okPad = PatchTrampoline(gta::kPadUpdateMouse, 6, kExpPadUpd, reinterpret_cast<void *>(&hkPadUpdateMouse), reinterpret_cast<void **>(&g_origPadUpdateMouse));
	m_cacheGen.fetch_add(1u, std::memory_order_release);
	m_installed = okPad;
	LogInfo("Camera1000Hz: installed (PadMouse=%d YPatchedToX=%d DInput=%d SphericalOrbit=1 ZeroLagRawInput=1)",
	        okPad ? 1 : 0, m_yPatchedToX ? 1 : 0, m_vanillaDInputMouse ? 1 : 0);
	return m_installed;
}

void Camera1000Hz::Shutdown()
{
	m_installed = false;
	m_cacheGen.fetch_add(1u, std::memory_order_release);
}

void Camera1000Hz::NotifySimTickStarted()
{
	InterlockedIncrement(&m_simTickId);
}

bool Camera1000Hz::IsWhitelistedMode(int16_t mode)
{
	switch (mode) {
	case 4: case 3: case 18: case 22: case 53: case 55: case 65:
	case 7: case 34: case 45: case 46: case 8: case 51: case 16:
		return true;
	default: return false;
	}
}

bool Camera1000Hz::IsFirstPersonMode(int16_t mode)
{
	switch (mode) {
	case 7: case 8: case 16: case 34: case 45: case 46: case 51:
		return true;
	default:
		return false;
	}
}

void Camera1000Hz::SeedModeCalibration(int16_t mode, CalibEntry &c) const
{
	float accelH = 0.0025f, accelV = 0.0015f;
	uint8_t xInv = 0, yInv = 1;
	SafeReadBytes(reinterpret_cast<const void *>(gta::kMouseAccelHorz), &accelH, 4);
	SafeReadBytes(reinterpret_cast<const void *>(gta::kMouseAccelVert), &accelV, 4);
	SafeReadBytes(reinterpret_cast<const void *>(gta::kMousePointerXInvert), &xInv, 1);
	SafeReadBytes(reinterpret_cast<const void *>(gta::kMousePointerYInvert), &yInv, 1);
	if (!isfinite(accelH) || accelH <= 1e-6f || accelH > 0.2f) accelH = 0.0025f;
	if (!isfinite(accelV) || accelV <= 1e-6f || accelV > 0.2f) accelV = 0.0015f;
	const float xSign = xInv ? -1.0f : 1.0f;
	const float ySign = yInv ? -1.0f : 1.0f;

	// GTA:SA CCam horizontal/vertical multipliers (verified in gtasa-pc-matching Camera.cpp):
	// Mode 4 ALWAYS uses accelH for both X & Y; aim/1st-person modes use accelV UNLESS Y-Axis_Sensitivity_Fix patched 0x52228E to accelH!
	float mulYaw = -2.5f, mulPitch = 2.5f;
	const float aimV = m_yPatchedToX ? accelH : accelV;
	float useV = accelH;
	switch (mode) {
	case 53: case 55: case 65:
		mulYaw = -2.5f; mulPitch = 4.0f; useV = aimV; break;
	case 7: case 34: case 8: case 51: case 45: case 46:
		mulYaw = -3.0f; mulPitch = 3.0f; useV = aimV; break;
	case 3: case 18: case 22:
		mulYaw = -2.0f; mulPitch = 2.0f; useV = accelH; break;
	case 16:
		mulYaw = -3.0f; mulPitch = 4.0f; useV = aimV; break;
	default:
		break;
	}
	// Transfer empirical mousefix/DPI scale from already-calibrated m4 or m53 so cold-start quick-scopes (+C / <400ms RMB) start exact!
	float empGain = 1.0f;
	const CalibEntry &r4 = m_calib[4], &r53 = m_calib[53];
	const CalibEntry *ref = (mode != 4 && r4.seeded && r4.yawHits >= 2u && fabsf(r4.lastAccelH - accelH) < 1e-7f) ? &r4
	                      : (mode != 53 && r53.seeded && r53.yawHits >= 2u && fabsf(r53.lastAccelH - accelH) < 1e-7f) ? &r53 : nullptr;
	if (ref && (2.5f * accelH) > 1e-7f) empGain = (std::clamp)(fabsf(ref->scaleYaw) / (2.5f * accelH), 0.02f, 20.0f);
	c.scaleYaw = mulYaw * xSign * accelH * empGain; c.scalePitch = mulPitch * ySign * useV * empGain;
	c.lastAccelH = accelH; c.lastAccelV = accelV; c.xInv = xInv; c.yInv = yInv;
	c.yawHits = 0; c.pitchHits = 0; c.yawTrack = {}; c.pitchTrack = {}; c.seeded = true; c.empSeeded = (ref != nullptr);
}

void Camera1000Hz::OnPadUpdateMouse()
{
	auto &raw = RawInputThread::Instance();
	if (!raw.IsRunning()) return;
	int32_t unusedDx = 0, unusedDy = 0, curRawX = 0, curRawY = 0, clickX = 0, clickY = 0;
	uint32_t latch = 0; int64_t clickQpc = 0;
	raw.DrainSimMouse(unusedDx, unusedDy, latch);
	raw.ReadTotalRaw(curRawX, curRawY);
	const bool gotClick = raw.ConsumeClickWatermark(clickX, clickY, &clickQpc);
	if (!(!mc::IsGtaInputLocked() && raw.IsGameFocused() && !raw.IsAnyCursorVisible())) {
		if (!raw.IsGameFocused()) memset(reinterpret_cast<void *>(gta::kNewMouseState), 0, sizeof(GtaMouseState));
		m_baseRawX = m_tickBaseRawX = m_prevRawX = curRawX; m_baseRawY = m_tickBaseRawY = m_prevRawY = curRawY;
		m_tickConsumedDx = m_tickConsumedDy = m_tickRawDx = m_tickRawDy = m_tickBaseLagX = m_tickBaseLagY = 0;
		m_tickLmbHeld = m_tickRmbHeld = m_tickClickValid = m_tickBaseFb = false;
		m_tickGtaDx = m_tickGtaDy = 0.0f; m_hasBaseRaw = true; m_padZeroRawAccum = 0; m_padMouseBlocked.store(false, std::memory_order_relaxed);
		return;
	}
	if (gotClick && !m_tickClickValid) {
		LARGE_INTEGER padLi{}; QueryPerformanceCounter(&padLi);
		m_tickClickValid = true; m_tickClickRawX = clickX; m_tickClickRawY = clickY;
		m_tickClickPostDx = curRawX - clickX; m_tickClickQpc = clickQpc; m_tickClickPadQpc = padLi.QuadPart;
	}
	auto *ms = reinterpret_cast<GtaMouseState *>(gta::kNewMouseState);
	if (ms->x != 0.0f || ms->y != 0.0f || ms->lmb != 0 || ms->rmb != 0 || ms->mmb != 0) {
		m_padZeroRawAccum = 0; m_padMouseBlocked.store(false, std::memory_order_relaxed);
	} else if (m_hasBaseRaw) {
		m_padZeroRawAccum += abs(curRawX - m_prevRawX) + abs(curRawY - m_prevRawY);
		if (m_padZeroRawAccum >= 12) m_padMouseBlocked.store(true, std::memory_order_relaxed);
	}
	if (!m_padMouseBlocked.load(std::memory_order_relaxed) && !m_prevSnap.mouseIgnored &&
	    (latch & (RawInputThread::kBtnLmb | RawInputThread::kBtnRmb | RawInputThread::kBtnMmb))) {
		if ((latch & RawInputThread::kBtnLmb) && ms->lmb == 0) ms->lmb = 255;
		if ((latch & RawInputThread::kBtnRmb) && ms->rmb == 0) ms->rmb = 255;
		if ((latch & RawInputThread::kBtnMmb) && ms->mmb == 0) ms->mmb = 255;
	}
	m_tickLmbHeld |= (ms->lmb != 0);
	m_tickRmbHeld |= (ms->rmb != 0);
	if (isfinite(ms->x)) m_tickGtaDx += ms->x;
	if (isfinite(ms->y)) m_tickGtaDy += ms->y;

	if (m_hasBaseRaw) {
		const int32_t rawDx = curRawX - m_baseRawX, rawDy = curRawY - m_baseRawY;
		const bool finXY = isfinite(ms->x) && isfinite(ms->y);
		const int32_t mx = finXY ? static_cast<int32_t>(lroundf(ms->x)) : 0, my = finXY ? static_cast<int32_t>(lroundf(ms->y)) : 0;
		const bool exactInt = finXY && (fabsf(ms->x - static_cast<float>(mx)) < 1e-3f) && (fabsf(ms->y - static_cast<float>(my)) < 1e-3f);
		if (finXY) {
			if (abs(rawDx) >= 2) {
				if (exactInt && abs(mx - rawDx) <= 2) { if (m_rawParityXStreak < 255u && ++m_rawParityXStreak >= 6u) m_verifiedRawParityX = true; }
				else if (!exactInt || abs(mx - rawDx) > 8) { m_rawParityXStreak = 0u; m_verifiedRawParityX = false; }
			}
			if (abs(rawDy) >= 2 && abs(my) >= 2) {
				const int8_t ds = (exactInt && abs(my - rawDy) <= 2) ? 1 : ((exactInt && abs(my + rawDy) <= 2) ? -1 : 0);
				if (ds != 0) { if (m_rawParityYSign != ds) { m_rawParityYSign = ds; m_rawParityYStreak = 1u; m_verifiedRawParityY = false; } else if (m_rawParityYStreak < 255u && ++m_rawParityYStreak >= 4u) m_verifiedRawParityY = true; }
				else if (!exactInt || (m_rawParityYSign != 0 && abs(m_rawParityYSign * my - rawDy) > 8)) { m_rawParityYStreak = 0u; m_verifiedRawParityY = false; }
			}
		}
		const int8_t ySgn = (m_rawParityYSign != 0) ? m_rawParityYSign : (m_vanillaDInputMouse ? 1 : 0);
		const int32_t myN = ySgn * my;
		const bool okX = m_verifiedRawParityX && finXY && abs(mx - rawDx) <= 8 && (rawDx == 0 || mx == 0 || ((mx > 0) == (rawDx > 0)));
		const bool okY = m_verifiedRawParityY && (ySgn != 0) && finXY && abs(myN - rawDy) <= 8 && (rawDy == 0 || myN == 0 || ((myN > 0) == (rawDy > 0)));
		const int32_t stepX = okX ? mx : rawDx, stepY = okY ? myN : rawDy;
		m_tickRawDx += curRawX - m_prevRawX; m_tickRawDy += curRawY - m_prevRawY; m_tickConsumedDx += stepX; m_tickConsumedDy += stepY; m_baseRawX += stepX; m_baseRawY += stepY;
		m_tickBaseLagX = curRawX - m_baseRawX; m_tickBaseLagY = curRawY - m_baseRawY; m_tickBaseFb |= (!okX || !okY);
	} else {
		m_tickConsumedDx = m_tickConsumedDy = m_tickRawDx = m_tickRawDy = m_tickBaseLagX = m_tickBaseLagY = 0;
		m_baseRawX = curRawX; m_baseRawY = curRawY; m_tickBaseFb = false; m_hasBaseRaw = true;
	}
	m_prevRawX = curRawX; m_prevRawY = curRawY;
	m_tickBaseRawX = m_baseRawX; m_tickBaseRawY = m_baseRawY;
}

void Camera1000Hz::PublishSimView(const D3DMATRIX &simView, const D3DMATRIX &simProj, uint64_t frameId, int64_t simPeriodQpc, const void *snappedVehicle)
{
	if (!g_cfg.cameraInterp) {
		m_worldHandoff = {};
		m_hasPrev = m_lastAllowed = false; m_emaPeriodQpc = m_prevSpanQpc = m_prevPublishQpc = m_interpOriginQpc = 0;
		m_nomLockStreak = m_slowStreak = 0;
		return;
	}
	LARGE_INTEGER nowLi{}, freqLi{};
	QueryPerformanceCounter(&nowLi); QueryPerformanceFrequency(&freqLi);
	if (freqLi.QuadPart > 0) m_qpcFreq = freqLi.QuadPart;

	const int64_t nomPeriod = (simPeriodQpc > 0) ? simPeriodQpc : 1;
	const int64_t nomDiff = (nomPeriod >= m_lastNomPeriodQpc) ? (nomPeriod - m_lastNomPeriodQpc) : (m_lastNomPeriodQpc - nomPeriod);
	if (m_lastNomPeriodQpc > 0 && nomDiff * 10LL > m_lastNomPeriodQpc) {
		m_emaPeriodQpc = nomPeriod; m_interpOriginQpc = nowLi.QuadPart; m_nomLockStreak = m_slowStreak = 0;
	}
	m_lastNomPeriodQpc = nomPeriod;
	// Lock to exact nomPeriod when Sim keeps up; fast-attack + 4-tick return hysteresis when CPU-bound.
	const int64_t onTargetHi = (nomPeriod * 27LL) / 25LL;
	const int64_t maxValidDt = (std::max)(nomPeriod * 6LL, freqLi.QuadPart / 4LL);
	const int64_t dt = (m_hasPrev && m_prevPublishQpc > 0) ? nowLi.QuadPart - m_prevPublishQpc : 0;
	if (dt > 0) {
		if (dt >= nomPeriod / 2 && dt <= onTargetHi) {
			m_slowStreak = 0;
			if (m_emaPeriodQpc <= 0 || m_emaPeriodQpc == nomPeriod) m_emaPeriodQpc = nomPeriod;
			else if (++m_nomLockStreak >= 2u) { m_emaPeriodQpc = nomPeriod; m_nomLockStreak = 0; }
			else m_emaPeriodQpc = (std::max)(nomPeriod, (m_emaPeriodQpc + dt) / 2);
		} else if (dt > onTargetHi && dt <= maxValidDt) {
			m_nomLockStreak = 0; if (m_slowStreak < 255u) ++m_slowStreak;
			const int64_t dtCl = (m_emaPeriodQpc > 0) ? (std::min)(dt, (m_emaPeriodQpc * 3LL) / 2LL) : dt;
			if (m_emaPeriodQpc <= 0) m_emaPeriodQpc = dt;
			else if (dtCl > m_emaPeriodQpc) m_emaPeriodQpc = (m_slowStreak >= 2u) ? ((m_emaPeriodQpc + dtCl) / 2) : ((m_emaPeriodQpc * 3 + dtCl) / 4);
			else m_emaPeriodQpc = (std::max)(nomPeriod, (m_emaPeriodQpc * 3 + dtCl) / 4);
		}
	}
	const int64_t usePeriod = (m_emaPeriodQpc > 0) ? m_emaPeriodQpc : nomPeriod;
	int64_t originQpc = nowLi.QuadPart;
	if (m_hasPrev && m_interpOriginQpc > 0 && usePeriod == nomPeriod) {
		const int64_t expected = m_interpOriginQpc + usePeriod, err = nowLi.QuadPart - expected;
		if (((err < 0) ? -err : err) <= usePeriod / 4) originQpc = expected + err / 4;
		if (originQpc > nowLi.QuadPart) originQpc = nowLi.QuadPart;
	}
	const int64_t prevPubQpc = m_prevPublishQpc;
	const float simDtMs = (freqLi.QuadPart > 0)
		? static_cast<float>(static_cast<double>(dt) * 1000.0 / static_cast<double>(freqLi.QuadPart))
		: 0.0f;
	m_prevPublishQpc  = nowLi.QuadPart;
	m_interpOriginQpc = originQpc;

	Snapshot next{};
	next.currView     = simView;
	next.frameId      = frameId;
	next.publishQpc   = originQpc;
	next.simPeriodQpc = usePeriod;
	next.baseRawX     = m_tickBaseRawX;
	next.baseRawY     = m_tickBaseRawY;

	ExtractViewCamPos(simView, next.currPos);

	float c0[3] = { simView._11, simView._21, simView._31 };
	float c1[3] = { simView._12, simView._22, simView._32 };
	float c2[3] = { simView._13, simView._23, simView._33 };
	Vec3Normalize(c0); Vec3Normalize(c1); Vec3Normalize(c2);
	DecomposeViewBasis(c0, c1, c2, next.currYaw, next.currPitch, next.currRoll, next.flipRight);
	if (!IsFiniteMat4(simView) || !IsFinite3(next.currPos) || !isfinite(next.currYaw) || !isfinite(next.currPitch) || !isfinite(next.currRoll)) {
		next.snapped = true; next.subTickAllowed = false; m_lastAllowed = false;
		const uint32_t s = static_cast<uint32_t>(frameId & (kRingSlots - 1u)), q = m_slotSeq[s].load(std::memory_order_relaxed);
		m_slotSeq[s].store(q + 1u, std::memory_order_release); std::atomic_thread_fence(std::memory_order_release);
		m_snaps[s] = next; m_slotSeq[s].store(q + 2u, std::memory_order_release);
		return;
	}

	bool allow = false;
	CamProbeState probe{};
	const float nextStepMs = (freqLi.QuadPart > 0) ? static_cast<float>(static_cast<double>(usePeriod) * 1000.0 / static_cast<double>(freqLi.QuadPart)) : 10.0f;
	ProbeGtaCameraState(probe, nextStepMs);
	if (probe.valid) {
		next.mode          = probe.mode;
		next.fovScale      = probe.fov * 0.0125f;
		next.isFirstPerson = IsFirstPersonMode(next.mode);
		next.hasTarget     = probe.hasTargetPos && !next.isFirstPerson;
		if (next.hasTarget) {
			next.pivotZ = probe.pivotZ;
			memcpy(next.currTargetPos, probe.targetPos, sizeof(next.currTargetPos));
			const float worldOff[3] = {
				next.currPos[0] - next.currTargetPos[0],
				next.currPos[1] - next.currTargetPos[1],
				next.currPos[2] - next.currTargetPos[2]
			};
			WorldOffsetToYawLocal(worldOff, next.currYaw, next.localOffCurr);
		}
		if (!probe.cutsceneBlocked && probe.menuActive == 0 && RawInputThread::Instance().IsGameFocused()) {
			if (IsWhitelistedMode(next.mode))
				allow = true;
		}
	}

	const bool sameTarget = m_hasPrev && (probe.targetEnt != nullptr) && (probe.targetEnt == m_prevTargetEnt);
	const bool sameMode   = sameTarget && (next.mode == m_prevMode);
	// Smooth 3rd-person aim enter/exit (MODE_FOLLOWPED 4 <-> MODE_AIMWEAPON 53) on the same ped is continuous
	// in GTA:SA (camera glides to shoulder & FOV zooms 70 <-> 55): never snap/freeze for a full Sim tick!
	const bool smoothAimBlend = sameTarget && !next.isFirstPerson && !m_prevSnap.isFirstPerson &&
	                            ((next.mode == 4 && m_prevMode == 53) || (next.mode == 53 && m_prevMode == 4));
	uint8_t snapMask = 0u;
	if (m_hasPrev) {
		memcpy(next.prevPos, m_prevSnap.currPos, sizeof(next.prevPos));
		const float dx = next.currPos[0] - m_prevSnap.currPos[0];
		const float dy = next.currPos[1] - m_prevSnap.currPos[1];
		const float dz = next.currPos[2] - m_prevSnap.currPos[2];
		const float dYawAbs = fabsf(WrapPi(next.currYaw - m_prevSnap.currYaw));
		const float dPitAbs = fabsf(next.currPitch - m_prevSnap.currPitch);
		float dLoc2 = 0.0f;
		if (next.hasTarget && m_prevSnap.hasTarget) {
			const float dlx = next.localOffCurr[0] - m_prevSnap.localOffCurr[0];
			const float dly = next.localOffCurr[1] - m_prevSnap.localOffCurr[1];
			const float dlz = next.localOffCurr[2] - m_prevSnap.localOffCurr[2];
			dLoc2 = dlx * dlx + dly * dly + dlz * dlz;
		}
		// Snap only on genuine teleports (speed-aware), unexplained >150deg cuts, flipRight, or real mode/target switches.
		const bool hardJustSwitched = probe.justSwitched && !smoothAimBlend && (!sameMode || (dYawAbs > 1.35f && abs(m_tickConsumedDx) < 4) || dLoc2 > 6.25f);
		const float expYaw = (!m_prevSnap.mouseIgnored && abs(m_tickConsumedDx) >= 8) ? (static_cast<float>(m_tickConsumedDx) * m_prevSnap.scaleYaw * ((m_prevSnap.fovScale > 0.05f) ? m_prevSnap.fovScale : next.fovScale) * m_prevSnap.liveMouseGain) : 0.0f;
		if (ShouldSnapCameraPosition(dx * dx + dy * dy + dz * dz, simDtMs, next.mode, probe.targetRoot, snappedVehicle))
			snapMask |= 0x01u;
		if (fabsf(WrapPi((next.currYaw - m_prevSnap.currYaw) - expYaw)) > 2.62f || (dYawAbs > 1.30f && abs(m_tickConsumedDx) < 8)) snapMask |= 0x02u;
		if (dPitAbs > 1.8f) snapMask |= 0x04u; if (next.flipRight != m_prevSnap.flipRight) snapMask |= 0x08u;
		if (hardJustSwitched)                       snapMask |= 0x10u;
		if (!smoothAimBlend && !sameMode)           snapMask |= sameTarget ? 0x20u : 0x40u;
		if (prevPubQpc > 0 && (nowLi.QuadPart - prevPubQpc) > maxValidDt) snapMask |= 0x80u;
		if (!IsFinite3(m_prevSnap.currPos) || !isfinite(m_prevSnap.currYaw) || !isfinite(m_prevSnap.currPitch) || !isfinite(m_prevSnap.currRoll)) snapMask |= 0x80u;
		next.snapped = (snapMask != 0u);
	} else {
		memcpy(next.prevPos, next.currPos, sizeof(next.prevPos));
		snapMask     = 0x80u;
		next.snapped = true;
		m_hasPrev    = true;
	}
	// C0-continuous handoff + velocity-consistent playback span (<=1.25x catch-up, zero post-spike 2.8x teleports).
	float uPrev = 0.0f;
	if (!next.snapped && !m_prevSnap.snapped && m_prevSnap.publishQpc > 0 && m_prevSnap.simPeriodQpc > 0) {
		const float prevA = MapSmoothAlpha(static_cast<float>(static_cast<double>(originQpc - m_prevSnap.publishQpc) / static_cast<double>(m_prevSnap.simPeriodQpc)));
		uPrev = (std::clamp)(1.0f - prevA, -0.35f, 0.98f);
	}
	int64_t spanQpc = usePeriod;
	if (!next.snapped && m_hasPrev && prevPubQpc > 0) {
		const int64_t maxSpan = (std::min)(maxValidDt, usePeriod * 2LL);
		const int64_t realDt = (std::clamp)(nowLi.QuadPart - prevPubQpc, nomPeriod / 2, maxSpan), prevSpan = (m_prevSpanQpc > 0) ? m_prevSpanQpc : m_prevSnap.simPeriodQpc;
		spanQpc = (std::clamp)(realDt + static_cast<int64_t>(static_cast<double>(uPrev) * static_cast<double>(prevSpan)), nomPeriod / 2, maxSpan);
		if (usePeriod != nomPeriod || spanQpc > onTargetHi) {
			const int64_t minP = static_cast<int64_t>(static_cast<double>(spanQpc) / 1.25);
			if (minP > next.simPeriodQpc) next.simPeriodQpc = minP;
		}
	}
	m_prevSpanQpc = spanQpc;
	m_worldHandoff.Update(uPrev, dt, onTargetHi, freqLi.QuadPart);
	if (!next.snapped && fabsf(uPrev) > 1e-4f) {
		for (int i = 0; i < 3; ++i)
			next.prevPos[i] = m_prevSnap.currPos[i] + uPrev * (m_prevSnap.prevPos[i] - m_prevSnap.currPos[i]);
	}
	next.currProjY = (isfinite(simProj._22) && fabsf(simProj._22) > 0.05f) ? fabsf(simProj._22) : 0.0f;
	next.prevProjY = (!next.snapped && m_prevSnap.currProjY > 0.05f)
		? (m_prevSnap.currProjY + uPrev * (m_prevSnap.prevProjY - m_prevSnap.currProjY))
		: next.currProjY;

	if (next.hasTarget) {
		if (!next.snapped && m_prevSnap.hasTarget) {
			const float targetU = m_worldHandoff.TargetU(m_prevSnap.mode, uPrev);
			InterpolateCameraTarget(m_prevSnap.mode, m_prevSnap.prevTargetPos, m_prevSnap.currTargetPos, targetU, next.prevTargetPos);
			const float uPrevLoc = (std::clamp)(uPrev, -0.25f, 0.98f);
			for (int i = 0; i < 3; ++i)
				next.localOffPrev[i]  = m_prevSnap.localOffCurr[i]  + uPrevLoc * (m_prevSnap.localOffPrev[i]  - m_prevSnap.localOffCurr[i]);
		} else {
			memcpy(next.prevTargetPos, next.currTargetPos, sizeof(next.prevTargetPos));
			memcpy(next.localOffPrev,  next.localOffCurr,  sizeof(next.localOffPrev));
		}
	}

	// Per-mode automatic sensitivity calibration (works with any sensfix/mousefix/DPI, immune to recoil & wall push).
	const uint32_t mIdx = (next.mode >= 0 && next.mode < static_cast<int16_t>(kMaxCamMode)) ? static_cast<uint32_t>(next.mode) : 0u;
	CalibEntry &cal = m_calib[mIdx];
	uint8_t curXInv = 0, curYInv = 1; float curAccelH = cal.lastAccelH, curAccelV = cal.lastAccelV;
	SafeReadBytes(reinterpret_cast<const void *>(gta::kMousePointerXInvert), &curXInv, 1);
	SafeReadBytes(reinterpret_cast<const void *>(gta::kMousePointerYInvert), &curYInv, 1);
	SafeReadBytes(reinterpret_cast<const void *>(gta::kMouseAccelHorz), &curAccelH, 4);
	SafeReadBytes(reinterpret_cast<const void *>(gta::kMouseAccelVert), &curAccelV, 4);
	const bool accelChg = (isfinite(curAccelH) && curAccelH > 1e-6f && fabsf(curAccelH - cal.lastAccelH) > 1e-7f) || (isfinite(curAccelV) && curAccelV > 1e-6f && fabsf(curAccelV - cal.lastAccelV) > 1e-7f);
	const bool needEmp = (cal.yawHits == 0u && !cal.empSeeded) && ((next.mode != 4 && m_calib[4].yawHits >= 2u) || (next.mode != 53 && m_calib[53].yawHits >= 2u));
	if (!cal.seeded || cal.xInv != curXInv || cal.yInv != curYInv || accelChg || needEmp) SeedModeCalibration(next.mode, cal);

	const float actualDYaw   = next.snapped ? 0.0f : WrapPi(next.currYaw - m_prevSnap.currYaw);
	const float actualDPitch = next.snapped ? 0.0f : (next.currPitch - m_prevSnap.currPitch);
	const float actualDRoll  = next.snapped ? 0.0f : WrapPi(next.currRoll - m_prevSnap.currRoll);

	const float prevFovScale   = (m_prevSnap.fovScale > 0.05f) ? m_prevSnap.fovScale : next.fovScale;
	const float prevScaleYaw   = (m_hasPrev && fabsf(m_prevSnap.scaleYaw)   > 1e-7f) ? m_prevSnap.scaleYaw   : cal.scaleYaw;
	const float prevScalePitch = (m_hasPrev && fabsf(m_prevSnap.scalePitch) > 1e-7f) ? m_prevSnap.scalePitch : cal.scalePitch;
	const float prevMouseGain      = m_hasPrev ? m_prevSnap.liveMouseGain      : probe.transMouseGain;
	const float prevMouseGainPitch = m_hasPrev ? m_prevSnap.liveMouseGainPitch : probe.transMouseGainPitch;

	const int32_t consumedDx = m_tickConsumedDx, consumedDy = m_tickConsumedDy;
	const int32_t rawDxTick  = m_tickRawDx,      rawDyTick  = m_tickRawDy;
	const int32_t baseLagX   = m_tickBaseLagX,   baseLagY   = m_tickBaseLagY;
	const bool    baseFb     = m_tickBaseFb;
	const float   gtaDx      = m_tickGtaDx,      gtaDy      = m_tickGtaDy;
	const bool    lmbHeld    = m_tickLmbHeld,    rmbHeld    = m_tickRmbHeld;
	const bool    clickValid = m_tickClickValid, clickHasFire = m_tickClickHasFire, clickHasLive = m_tickClickHasLive;
	const int32_t clickRawX  = m_tickClickRawX,  clickRawY = m_tickClickRawY, clickPostDx = m_tickClickPostDx;
	const int64_t clickQpc   = m_tickClickQpc,   clickPadQpc = m_tickClickPadQpc;
	const float   clickFireYaw = m_tickClickFireYaw, clickFirePit = m_tickClickFirePit;
	const float   clickLiveYaw = m_tickClickLiveYaw, clickLivePit = m_tickClickLivePit, clickPostDrf = m_tickClickPostDrf;
	m_tickConsumedDx = m_tickConsumedDy = m_tickRawDx = m_tickRawDy = m_tickBaseLagX = m_tickBaseLagY = 0;
	m_tickGtaDx = m_tickGtaDy = 0.0f;
	m_tickLmbHeld = m_tickRmbHeld = m_tickClickValid = m_tickClickHasFire = m_tickClickHasLive = m_tickBaseFb = false;

	// Never calibrate while CCamera::m_uiTransitionState != 0 (GTA cosine-attenuates simView 0..4% during 4<->53!),
	// strictly enforce sameSign, and allow consistent-streak lock/re-lock when mousefix/DPI differs >2x from GTA seed.
	if (!next.snapped && allow && sameMode && !probe.inTransition && !m_prevInTransition && next.fovScale > 0.05f) {
		auto updateAxis = [](float &scale, uint32_t &hits, CalibAxisTrack &trk, float meas) {
			if (!isfinite(meas) || (meas * scale) <= 0.0f || fabsf(meas) < 1e-6f || fabsf(meas) > 0.05f) return;
			const float ratio = (fabsf(scale) > 1e-7f) ? fabsf(meas / scale) : 1.0f;
			if (ratio > 0.5f && ratio < 2.0f) {
				const float k = (hits < 4u) ? 0.50f : 0.15f;
				scale = scale * (1.0f - k) + meas * k; ++hits; trk.candStreak = 0u;
			} else if (trk.candStreak == 0u || fabsf(meas - trk.candVal) > 0.25f * fabsf(trk.candVal)) {
				trk.candVal = meas; trk.candStreak = 1u;
			} else {
				trk.candVal = 0.5f * (trk.candVal + meas);
				if (++trk.candStreak >= ((hits < 2u) ? 2u : 3u)) { scale = trk.candVal; hits = 2u; trk.candStreak = 0u; }
			}
		};
		const bool isVeh = (next.mode == 3 || next.mode == 18 || next.mode == 22);
		if (abs(consumedDx) >= (isVeh ? 10 : 4) && fabsf(actualDYaw) > 0.0005f && fabsf(actualDYaw) < 2.2f)
			updateAxis(cal.scaleYaw, cal.yawHits, cal.yawTrack, actualDYaw / (static_cast<float>(consumedDx) * next.fovScale));
		if (!lmbHeld && abs(consumedDy) >= (isVeh ? 6 : 4) && fabsf(actualDPitch) > 0.0005f &&
		    fabsf(next.currPitch) < 1.35f && fabsf(m_prevSnap.currPitch) < 1.35f)
			updateAxis(cal.scalePitch, cal.pitchHits, cal.pitchTrack, actualDPitch / (static_cast<float>(consumedDy) * next.fovScale));
	}

	next.scaleYaw           = cal.scaleYaw;
	next.scalePitch         = cal.scalePitch;
	next.liveMouseGain      = probe.transMouseGain;
	next.liveMouseGainPitch = probe.transMouseGainPitch;

	// C0-continuous mouse-predicted decomposition: only non-mouse residual interpolates across alpha.
	float predDYaw = 0.0f, predDPitch = 0.0f;
	const bool rawMoved = (abs(rawDxTick) + ((m_prevSnap.pitchClampDir != 0 && abs(rawDxTick) < 2) ? 0 : abs(rawDyTick))) >= 2;
	const bool camMovedAng = (fabsf(actualDYaw) > 1e-4f || fabsf(actualDPitch) > 1e-4f); if (camMovedAng) m_padMouseBlocked.store(false, std::memory_order_relaxed);
	const bool allowCamStillIgnore = !probe.inTransition && !m_prevInTransition && (prevMouseGain >= 0.05f);
	const bool explLock = m_uiCursorActive.load(std::memory_order_relaxed) || m_padMouseBlocked.load(std::memory_order_relaxed) || mc::IsGtaInputLocked();
	if (explLock || camMovedAng || next.snapped || !allowCamStillIgnore) m_camStillIgnored = false;
	else if (rawMoved) m_camStillIgnored = true;
	next.mouseIgnored = explLock || m_camStillIgnored;
	int32_t curRawX = next.baseRawX, curRawY = next.baseRawY;
	if (RawInputThread::Instance().IsRunning()) RawInputThread::Instance().ReadTotalRaw(curRawX, curRawY);
	const float unconsX = static_cast<float>(curRawX - next.baseRawX), unconsY = static_cast<float>(curRawY - next.baseRawY);
	const float prevEffGY = m_prevSnap.mouseIgnored ? 0.0f : (prevScaleYaw   * prevFovScale * prevMouseGain);
	const float prevEffGP = m_prevSnap.mouseIgnored ? 0.0f : (prevScalePitch * prevFovScale * prevMouseGainPitch);
	const float nextEffGY = next.mouseIgnored       ? 0.0f : (next.scaleYaw   * next.fovScale * next.liveMouseGain);
	const float nextEffGP = next.mouseIgnored       ? 0.0f : (next.scalePitch * next.fovScale * next.liveMouseGainPitch);
	const float gainStepY = (!next.snapped && (m_prevSnap.mouseIgnored == next.mouseIgnored) && fabsf(prevEffGY - nextEffGY) > 1e-7f) ? (std::clamp)(unconsX * (prevEffGY - nextEffGY), -0.5f, 0.5f) : 0.0f;
	const float gainStepP = (!next.snapped && (m_prevSnap.mouseIgnored == next.mouseIgnored) && fabsf(prevEffGP - nextEffGP) > 1e-7f) ? (std::clamp)(unconsY * (prevEffGP - nextEffGP), -0.4f, 0.4f) : 0.0f;
	if (!next.snapped && !m_prevSnap.mouseIgnored && RawInputThread::Instance().IsRunning()) {
		float minPit = -1.45f, maxPit = 1.45f;
		GetModePitchLimits(m_prevSnap.mode, m_prevSnap.currPitch, minPit, maxPit);
		predDYaw = (std::clamp)(static_cast<float>(consumedDx) * prevScaleYaw * prevFovScale * prevMouseGain, -12.56f, 12.56f);
		float rawPredPit = (std::clamp)(static_cast<float>(consumedDy) * prevScalePitch * prevFovScale * prevMouseGainPitch, -0.9f, 0.9f);
		if ((m_prevSnap.pitchClampDir > 0 && rawPredPit > 0.0f) || (m_prevSnap.pitchClampDir < 0 && rawPredPit < 0.0f))
			rawPredPit = 0.0f;
		predDPitch = (std::clamp)(m_prevSnap.currPitch + rawPredPit, minPit, maxPit) - m_prevSnap.currPitch;
		const bool hitPitWall = !probe.inTransition && !m_prevInTransition && !lmbHeld && (fabsf(next.currPitch) > 0.35f) &&
		                        (fabsf(rawPredPit) > 0.002f) && (fabsf(actualDPitch) < 0.0015f);
		if (hitPitWall) next.pitchClampDir = (rawPredPit > 0.0f) ? 1 : -1;
		else if (fabsf(rawPredPit) <= 0.002f && fabsf(actualDPitch) < 0.0015f) next.pitchClampDir = m_prevSnap.pitchClampDir;
		const float pNmY = Fin0(m_prevSnap.nonMouseDYaw), pNmP = Fin0(m_prevSnap.nonMouseDPitch), pNmR = Fin0(m_prevSnap.nonMouseDRoll);
		next.nonMouseDYaw   = WrapPi(actualDYaw - predDYaw - gainStepY + uPrev * pNmY);
		next.nonMouseDPitch = Fin0((hitPitWall && m_prevSnap.pitchClampDir != 0) ? 0.0f : (actualDPitch - predDPitch - ((next.pitchClampDir == 0 && m_prevSnap.pitchClampDir == 0) ? gainStepP : 0.0f) + uPrev * pNmP));
		next.nonMouseDRoll  = WrapPi(actualDRoll + uPrev * pNmR);
		if (next.hasTarget && fabsf(predDPitch) > 1e-5f) {
			const float cp = cosf(predDPitch), sp = sinf(predDPitch), lz = next.localOffPrev[2] - next.pivotZ;
			const float nx = next.localOffPrev[0] * cp - lz * sp, nz = next.localOffPrev[0] * sp + lz * cp + next.pivotZ;
			next.localOffPrev[0] = nx; next.localOffPrev[2] = nz;
		}
	} else if (next.snapped) { next.nonMouseDYaw = next.nonMouseDPitch = next.nonMouseDRoll = 0.0f; }
	else {
		next.nonMouseDYaw   = WrapPi(actualDYaw - gainStepY + uPrev * Fin0(m_prevSnap.nonMouseDYaw));
		next.nonMouseDPitch = Fin0(actualDPitch - gainStepP + uPrev * Fin0(m_prevSnap.nonMouseDPitch));
		next.nonMouseDRoll  = WrapPi(actualDRoll + uPrev * Fin0(m_prevSnap.nonMouseDRoll));
	}
	if (IsDebugSessionActive()) {
		DebugCamSimSample cs{}; cs.frameId = frameId; cs.mode = next.mode; cs.snapMask = snapMask; cs.snapped = next.snapped;
		cs.inTransition = probe.inTransition; cs.cbugActive = mc::sim::IsSubtickEngineActive(); cs.lmbHeld = lmbHeld; cs.rmbHeld = rmbHeld; cs.simDtMs = simDtMs;
		cs.periodMs = (freqLi.QuadPart > 0) ? static_cast<float>(static_cast<double>(next.simPeriodQpc) * 1000.0 / static_cast<double>(freqLi.QuadPart)) : 0.0f;
		cs.consumedDx = consumedDx; cs.consumedDy = consumedDy; cs.rawDx = rawDxTick; cs.rawDy = rawDyTick;
		cs.baseLagX = baseLagX; cs.baseLagY = baseLagY; cs.baseFallback = baseFb; cs.allow = allow; cs.hasTarget = next.hasTarget;
		cs.gtaDx = gtaDx; cs.gtaDy = gtaDy; cs.simYaw = next.currYaw; cs.simPitch = next.currPitch; cs.uPrev = uPrev;
		memcpy(cs.camPos, next.currPos, sizeof(cs.camPos)); memcpy(cs.tgtPos, next.currTargetPos, sizeof(cs.tgtPos));
		memcpy(cs.locCurr, next.localOffCurr, sizeof(cs.locCurr)); memcpy(cs.locPrev, next.localOffPrev, sizeof(cs.locPrev));
		cs.fov = probe.fov; cs.subUsed = m_subCamUsed;
		if (probe.hasCcamPos) {
			const float dx1 = next.currPos[0] - probe.ccamPos[0], dy1 = next.currPos[1] - probe.ccamPos[1], dz1 = next.currPos[2] - probe.ccamPos[2];
			const float dx2 = next.currPos[0] - probe.camSrcPos[0], dy2 = next.currPos[1] - probe.camSrcPos[1], dz2 = next.currPos[2] - probe.camSrcPos[2];
			cs.dCcam = sqrtf(dx1 * dx1 + dy1 * dy1 + dz1 * dz1); cs.dSrc = sqrtf(dx2 * dx2 + dy2 * dy2 + dz2 * dz2);
		}
		cs.dTgtMat = probe.dTgtMat;
		cs.actualDYaw = actualDYaw; cs.actualDPitch = actualDPitch; cs.predDYaw = predDYaw; cs.predDPitch = predDPitch;
		cs.nonMouseDYaw = next.nonMouseDYaw; cs.nonMouseDPitch = next.nonMouseDPitch;
		cs.cal4Yaw = m_calib[4].scaleYaw; cs.cal4Pit = m_calib[4].scalePitch; cs.cal4Hits = m_calib[4].yawHits;
		cs.cal53Yaw = m_calib[53].scaleYaw; cs.cal53Pit = m_calib[53].scalePitch; cs.cal53Hits = m_calib[53].yawHits;
		cs.cal18Yaw = m_calib[18].scaleYaw; cs.cal18Pit = m_calib[18].scalePitch; cs.cal18Hits = m_calib[18].yawHits;
		if (clickValid && m_hasPrev && !next.snapped && m_prevSnap.publishQpc > 0 && m_prevSnap.simPeriodQpc > 0) {
			float cYaw = clickLiveYaw, cPit = clickLivePit, cPostDrf = clickPostDrf;
			if (!clickHasLive) {
				const bool useClkSub = m_subCamUsed && m_subLast.valid && m_subLast.publishQpc > 0 && m_subLast.periodQpc > 0 && clickQpc >= m_subLast.publishQpc;
				const int64_t refPub = useClkSub ? m_subLast.publishQpc : m_prevSnap.publishQpc, refPer = useClkSub ? m_subLast.periodQpc : m_prevSnap.simPeriodQpc;
				const float uClk = (!useClkSub && m_prevSnap.snapped) ? 0.0f : (1.0f - MapSmoothAlpha(static_cast<float>(static_cast<double>(clickQpc - refPub) / static_cast<double>(refPer))));
				const int32_t cDx = clickRawX - (useClkSub ? m_subLast.baseRawX : m_prevSnap.baseRawX), cDy = clickRawY - (useClkSub ? m_subLast.baseRawY : m_prevSnap.baseRawY);
				const float cGainY = useClkSub ? (m_subLast.fovScale * m_subLast.liveMouseGain) : (prevFovScale * prevMouseGain), cGainP = useClkSub ? (m_subLast.fovScale * m_subLast.liveMouseGainPitch) : (prevFovScale * prevMouseGainPitch);
				const float cScY = useClkSub ? m_subLast.scaleYaw : prevScaleYaw, cScP = useClkSub ? m_subLast.scalePitch : prevScalePitch;
				cYaw = WrapPi((useClkSub ? m_subLast.currYaw : m_prevSnap.currYaw) - uClk * (useClkSub ? m_subLast.nonMouseDYaw : m_prevSnap.nonMouseDYaw) + (std::clamp)(static_cast<float>(cDx) * cScY * cGainY, -1.5f, 1.5f));
				cPit = (std::clamp)((useClkSub ? m_subLast.currPitch : m_prevSnap.currPitch) - uClk * (useClkSub ? m_subLast.nonMouseDPitch : m_prevSnap.nonMouseDPitch) + (std::clamp)(static_cast<float>(cDy) * cScP * cGainP, -0.9f, 0.9f), -1.45f, 1.45f);
				cPostDrf = static_cast<float>(clickPostDx) * cScY * cGainY;
			}
			cs.hasClick = true; const int64_t fireQpc = (clickPadQpc >= clickQpc) ? clickPadQpc : nowLi.QuadPart;
			cs.clickToSimMs = (fireQpc > clickQpc && freqLi.QuadPart > 0) ? static_cast<float>(static_cast<double>(fireQpc - clickQpc) * 1000.0 / static_cast<double>(freqLi.QuadPart)) : 0.0f;
			cs.bulletErrYaw = WrapPi((clickHasFire ? clickFireYaw : next.currYaw) - cYaw); cs.bulletErrPitch = (clickHasFire ? clickFirePit : next.currPitch) - cPit; cs.postClickDx = clickPostDx; cs.postClickDrift = cPostDrf;
		}
		DebugSessionRecordCamSim(cs);
	}

	if (IsCameraDebugRecording()) {
		CamDbgSimSample ds{}; ds.qpc = nowLi.QuadPart; ds.publishQpc = next.publishQpc; ds.simPeriodQpc = next.simPeriodQpc;
		ds.simDtMs = simDtMs; ds.frameId = frameId; ds.activeCam = probe.activeCam; ds.mode = next.mode; ds.prevMode = m_prevMode;
		ds.cam0Mode = probe.cam0Mode; ds.cam1Mode = probe.cam1Mode; ds.justSwitched = probe.justSwitched ? 1u : 0u;
		ds.smoothAim = smoothAimBlend ? 1u : 0u; ds.snapped = next.snapped ? 1u : 0u; ds.snapMask = snapMask; ds.allow = allow ? 1u : 0u;
		ds.hasTarget = next.hasTarget ? 1u : 0u; ds.flipRight = next.flipRight ? 1u : 0u; ds.lmbHeld = lmbHeld ? 1u : 0u; ds.rmbHeld = rmbHeld ? 1u : 0u;
		ds.targetEntLow = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(probe.targetEnt)); ds.consDx = consumedDx; ds.consDy = consumedDy;
		ds.gtaDx = gtaDx; ds.gtaDy = gtaDy; ds.baseRawX = next.baseRawX; ds.baseRawY = next.baseRawY; ds.scaleYaw = next.scaleYaw; ds.scalePitch = next.scalePitch;
		ds.yawHits = cal.yawHits; ds.pitchHits = cal.pitchHits; ds.fov = probe.fov; ds.fovScale = next.fovScale; ds.currProjY = next.currProjY; ds.prevProjY = next.prevProjY;
		ds.currYaw = next.currYaw; ds.currPitch = next.currPitch; ds.currRoll = next.currRoll; ds.actDYaw = actualDYaw; ds.actDPitch = actualDPitch;
		ds.predDYaw = predDYaw; ds.predDPitch = predDPitch; ds.nonMouseDYaw = next.nonMouseDYaw; ds.nonMouseDPitch = next.nonMouseDPitch;
		memcpy(ds.camPos, next.currPos, 12); memcpy(ds.tgtPos, next.currTargetPos, 12); memcpy(ds.locCurr, next.localOffCurr, 12); memcpy(ds.locPrev, next.localOffPrev, 12);
		CameraDebugRecordSim(ds);
	}

	if (allow && next.snapped && m_prevSnap.subTickAllowed)
		Diag().camSnaps.fetch_add(1u, std::memory_order_relaxed);
	FinalizeSubtickHandoff(next, frameId, originQpc, next.simPeriodQpc, allow, probe.inTransition, lmbHeld);
	next.subTickAllowed = allow;
	m_lastAllowed       = allow;
	m_lastTickRotated   = (fabsf(actualDYaw) > 1e-3f || fabsf(actualDPitch) > 1e-3f);
	m_lastMode          = next.mode;
	m_prevMode          = next.mode;
	m_prevInTransition  = probe.inTransition;
	m_prevTargetEnt     = probe.targetEnt;
	m_prevSnap          = next;

	const uint32_t slot = static_cast<uint32_t>(frameId & (kRingSlots - 1u));
	const uint32_t seq  = m_slotSeq[slot].load(std::memory_order_relaxed);
	m_slotSeq[slot].store(seq + 1u, std::memory_order_release);
	std::atomic_thread_fence(std::memory_order_release);
	m_snaps[slot] = next;
	m_slotSeq[slot].store(seq + 2u, std::memory_order_release);
}

bool Camera1000Hz::BuildLiveView(D3DMATRIX &outView, float &outSubTickAlpha, float &outProjScale, float &outRadarDYaw,
                                 int64_t nowQpc, uint64_t frameId) const
{
	outSubTickAlpha = 1.0f; outProjScale = 1.0f; outRadarDYaw = 0.0f;
	const int64_t rtDtQpc = (m_rtLastEvalQpc > 0 && nowQpc > m_rtLastEvalQpc) ? (nowQpc - m_rtLastEvalQpc) : 0;
	m_rtLastEvalQpc = nowQpc; m_rtLastSnapped = false; m_rtVehiclePubQpc = 0;
	ResetRtLocalAim();
	if (!g_cfg.cameraInterp)
		return false;

	const uint32_t gen = m_cacheGen.load(std::memory_order_acquire);
	if (gen != m_rtCachedGen || frameId != m_rtCachedFrameId || m_rtCachedSnap.frameId != frameId) {
		if (gen != m_rtCachedGen)
			m_rtCamAppliedBatch = 0u;
		const uint32_t slot = static_cast<uint32_t>(frameId & (kRingSlots - 1u));
		Snapshot tmp{};
		bool stable = false;
		for (int tries = 0; tries < 8; ++tries) {
			const uint32_t s0 = m_slotSeq[slot].load(std::memory_order_acquire);
			if (s0 & 1u) { YieldProcessor(); continue; }
			tmp = m_snaps[slot];
			std::atomic_thread_fence(std::memory_order_acquire);
			const uint32_t s1 = m_slotSeq[slot].load(std::memory_order_relaxed);
			if (s0 == s1) { stable = true; break; }
		}
		if (!stable || !tmp.subTickAllowed || tmp.publishQpc == 0 || tmp.simPeriodQpc <= 0) {
			return false;
		}
		if (tmp.frameId != frameId) {
			Diag().camMismatch.fetch_add(1u, std::memory_order_relaxed);
			return false;
		}
		m_rtCachedSnap    = tmp;
		m_rtCachedFrameId = frameId;
		m_rtCachedGen     = gen;
	}
	const Snapshot &s = m_rtCachedSnap;
	if (!s.subTickAllowed || s.publishQpc == 0 || s.simPeriodQpc <= 0) {
		return false;
	}

	const float alpha = MapSmoothAlpha(static_cast<float>(static_cast<double>(nowQpc - s.publishQpc) / static_cast<double>(s.simPeriodQpc)));
	const float u = s.snapped ? 0.0f : (1.0f - alpha);

	// 500Hz Cbug subtick overlay: strictly monotonic within frameId (never flip back to stale 100Hz s!).
	SubCamState sub{};
	const bool subReady = !s.snapped && s.hasTarget && !s.isFirstPerson && ReadSubCamLockFree(sub, nowQpc) &&
	                      sub.baseFrameId >= s.frameId && sub.baseFrameId <= s.frameId + 2u && sub.periodQpc > 0;
	const bool useSub = subReady && ((sub.mode == s.mode) || ((sub.mode == 4 || sub.mode == 53) && (s.mode == 4 || s.mode == 53)));
	m_rtLastSnapped = s.snapped || (useSub && sub.snapped); m_rtLastSnapFallback = s.snapped; float uCam = u;
	if (useSub) {
		const float subA = MapSmoothAlpha(static_cast<float>(static_cast<double>(nowQpc - sub.publishQpc) / static_cast<double>(sub.periodQpc)));
		uCam = 1.0f - subA;
	}
	const float   cCurrYaw  = useSub ? sub.currYaw        : s.currYaw,        cCurrPit  = useSub ? sub.currPitch      : s.currPitch,      cCurrRoll = useSub ? sub.currRoll       : s.currRoll;
	const float   cNmYaw    = useSub ? sub.nonMouseDYaw   : s.nonMouseDYaw,   cNmPit    = useSub ? sub.nonMouseDPitch : s.nonMouseDPitch, cNmRoll   = useSub ? sub.nonMouseDRoll  : s.nonMouseDRoll;
	const float   cScYaw    = useSub ? sub.scaleYaw       : s.scaleYaw,       cScPit    = useSub ? sub.scalePitch     : s.scalePitch,     cFovSc    = useSub ? sub.fovScale       : s.fovScale;
	const float   cMGain    = useSub ? sub.liveMouseGain  : s.liveMouseGain,  cMGainP   = useSub ? sub.liveMouseGainPitch : s.liveMouseGainPitch;
	const int32_t cBaseX    = useSub ? sub.baseRawX       : s.baseRawX,       cBaseY    = useSub ? sub.baseRawY       : s.baseRawY;

	int32_t liveDx = 0, liveDy = 0; float liveDxF = 0.0f, liveDyF = 0.0f, liveDYaw = 0.0f, liveDPitch = 0.0f;
	const bool cMouseIgn = useSub ? sub.mouseIgnored : s.mouseIgnored;
	const bool rawLiveOk = g_cfg.rawInput1000Hz && !cMouseIgn && !m_uiCursorActive.load(std::memory_order_relaxed) && RawInputThread::Instance().IsRunning() && !RawInputThread::Instance().IsAnyCursorVisible();
	if (rawLiveOk && (cMGain > 1e-4f || cMGainP > 1e-4f || (useSub && sub.tr.active))) {
		float fRawX = 0.0f, fRawY = 0.0f;
		RawInputThread::Instance().ReadTotalRawSmooth(nowQpc, rtDtQpc, (useSub && sub.tr.active) || s.snapped, fRawX, fRawY);
		liveDxF = fRawX - static_cast<float>(cBaseX); liveDyF = fRawY - static_cast<float>(cBaseY);
		liveDx = static_cast<int32_t>(lroundf(liveDxF)); liveDy = static_cast<int32_t>(lroundf(liveDyF));
	}
	if (useSub && sub.tr.active) {
		const float ageMs = (m_qpcFreq > 0) ? static_cast<float>(static_cast<double>(nowQpc - sub.publishQpc) * 1000.0 / static_cast<double>(m_qpcFreq)) : 0.0f;
		const float rLY = rawLiveOk ? (std::clamp)(liveDxF * cScYaw * cFovSc, -2.5f, 2.5f) : 0.0f;
		const float rLP = rawLiveOk ? (std::clamp)(liveDyF * cScPit * cFovSc, -0.9f, 0.9f) : 0.0f;
		float ey = 0.0f, ep = 0.0f, ew = sub.tr.baseW;
		if (EvalGtaTransition(sub.tr, rLY, rLP, ageMs, ey, ep, ew)) {
			const float eDec = EvalTransitionEntryDecay(sub.tr, ageMs, ew);
			liveDYaw = WrapPi(ey - sub.tr.baseEvalYaw) + eDec * sub.tr.entryYawOff; liveDPitch = (ep - sub.tr.baseEvalPitch) + eDec * sub.tr.entryPitchOff;
		}
	} else if (rawLiveOk && (cMGain > 1e-4f || cMGainP > 1e-4f)) {
		liveDYaw   = (std::clamp)(liveDxF * cScYaw * (cFovSc * cMGain),  -12.56f, 12.56f);
		liveDPitch = (std::clamp)(liveDyF * cScPit * (cFovSc * cMGainP), -0.9f, 0.9f);
	}

	const float yaw   = WrapPi(cCurrYaw - uCam * cNmYaw + liveDYaw);
	const float basePitch = cCurrPit - uCam * cNmPit;
	const int8_t cPitClamp = useSub ? sub.pitchClampDir : s.pitchClampDir;
	if ((cPitClamp > 0 && liveDPitch > 0.0f) || (cPitClamp < 0 && liveDPitch < 0.0f)) liveDPitch = 0.0f;
	float minPit = -1.45f, maxPit = 1.45f; GetModePitchLimits(useSub ? sub.mode : s.mode, basePitch, minPit, maxPit);
	const float pitch = (std::clamp)(basePitch + liveDPitch, minPit, maxPit), effLiveDPitch = pitch - basePitch;
	const float roll  = WrapPi(cCurrRoll - uCam * cNmRoll);

	const float cy = cosf(yaw), sy = sinf(yaw);
	float right[3], up[3], at[3];
	ReconstructViewBasis(cy, sy, pitch, roll, s.flipRight, right, up, at);

	float pos[3], dbgTgt[3]{}, dbgLoc[3]{}, dbgOrbitDP = 0.0f;
	if (s.hasTarget && !s.isFirstPerson) {
		const float uLoc = (std::clamp)(uCam, -0.25f, 1.0f);
		const float *cTgt = useSub ? sub.currTargetPos : s.currTargetPos, *pTgt = useSub ? sub.prevTargetPos : s.prevTargetPos;
		const float *cLoc = useSub ? sub.localOffCurr  : s.localOffCurr,  *pLoc = useSub ? sub.localOffPrev  : s.localOffPrev;
		float tgt[3];
		// The vehicle may already have discarded the previous pose across a long simulation gap.
		const bool cut = useSub && IsVehicleTarget(sub.mode) && mc::retained::RtVehicleHistoryReset(nowQpc, sub.publishQpc);
		InterpolateCameraTarget(useSub ? sub.mode : s.mode, pTgt, cTgt, cut ? 0.0f : uCam, tgt);
		float loc[3] = { cLoc[0] + (pLoc[0] - cLoc[0]) * uLoc, cLoc[1] + (pLoc[1] - cLoc[1]) * uLoc, cLoc[2] + (pLoc[2] - cLoc[2]) * uLoc };
		// Apply live vertical pitch orbit (sub.localOff already reflects sub.currPitch).
		const float orbitDPitch = effLiveDPitch;
		dbgOrbitDP = orbitDPitch;
		if (fabsf(orbitDPitch) > 1e-5f) {
			const float cp = cosf(orbitDPitch), sp = sinf(orbitDPitch), pivZ = useSub ? sub.pivotZ : s.pivotZ, lz = loc[2] - pivZ;
			const float nx = loc[0] * cp - lz * sp, nz = loc[0] * sp + lz * cp + pivZ;
			loc[0] = nx; loc[2] = nz;
		}
		memcpy(dbgTgt, tgt, sizeof(dbgTgt)); memcpy(dbgLoc, loc, sizeof(dbgLoc));
		float worldOff[3];
		YawLocalToWorldOffset(loc, cy, sy, worldOff);
		pos[0] = tgt[0] + worldOff[0]; pos[1] = tgt[1] + worldOff[1]; pos[2] = tgt[2] + worldOff[2];
	} else {
		pos[0] = s.currPos[0] + (s.prevPos[0] - s.currPos[0]) * u; pos[1] = s.currPos[1] + (s.prevPos[1] - s.currPos[1]) * u; pos[2] = s.currPos[2] + (s.prevPos[2] - s.currPos[2]) * u;
	}

	BuildViewMatrix(pos, right, up, at, outView);
	if (!IsFiniteMat4(outView) || !isfinite(yaw) || !isfinite(pitch) || !isfinite(roll)) return false;
	if (useSub && IsVehicleTarget(sub.mode)) m_rtVehiclePubQpc = sub.publishQpc;
	outSubTickAlpha = s.snapped ? 1.0f : alpha; outRadarDYaw = WrapPi(yaw - s.currYaw);
	if (s.hasTarget && !s.isFirstPerson && !s.snapped && IsAimingYawLockMode(useSub ? sub.mode : s.mode)) {
		const float aimDYaw = (useSub && mc::retained::HasLocalLivePose()) ? WrapPi(yaw - cCurrYaw) : outRadarDYaw;
		m_rtLocalAim[0] = dbgTgt[0]; m_rtLocalAim[1] = dbgTgt[1];
		m_rtLocalAim[2] = sinf(aimDYaw); m_rtLocalAim[3] = cosf(aimDYaw); m_rtLocalAimActive = true;
	}
	if (useSub && sub.fovScale > 0.05f && sub.prevFovScale > 0.05f && s.fovScale > 0.05f) {
		const float uFov = (std::clamp)(uCam, 0.0f, 1.0f);
		const float liveFov = (sub.fovScale + (sub.prevFovScale - sub.fovScale) * uFov) * 80.0f;
		const float simFov  = s.fovScale * 80.0f;
		if (fabsf(liveFov - simFov) > 0.02f && liveFov > 5.0f && liveFov < 165.0f && simFov > 5.0f && simFov < 165.0f)
			outProjScale = (std::clamp)(tanf(simFov * (kPi / 360.0f)) / tanf(liveFov * (kPi / 360.0f)), 0.5f, 2.0f);
	} else if (!s.snapped && s.currProjY > 0.05f && s.prevProjY > 0.05f && fabsf(s.currProjY - s.prevProjY) > 1e-4f) {
		const float uProj = (std::clamp)(u, 0.0f, 1.0f);
		const float interpProjY = s.currProjY + (s.prevProjY - s.currProjY) * uProj;
		outProjScale = (std::clamp)(interpProjY / s.currProjY, 0.5f, 2.0f);
	}
	if (IsDebugSessionActive()) {
		DebugCamRenderSample cr{ frameId, useSub ? sub.mode : s.mode, s.snapped, alpha, yaw, pitch, cCurrYaw, cCurrPit,
			{ pos[0], pos[1], pos[2] }, liveDx, liveDy, liveDYaw, effLiveDPitch, cNmYaw, cNmPit, useSub, s.hasTarget,
			uCam, roll, dbgOrbitDP, outProjScale, s.currPitch, { dbgTgt[0], dbgTgt[1], dbgTgt[2] }, { dbgLoc[0], dbgLoc[1], dbgLoc[2] } };
		DebugSessionRecordCamRender(cr);
		float pedDrf = -1.0f, pRoot[3]{};
		const int16_t dMode = useSub ? sub.mode : s.mode;
		const bool isVehM = (dMode == 3 || dMode == 18 || dMode == 22);
		if (s.hasTarget && !s.isFirstPerson && ((isVehM && mc::retained::ReadRtLocalVehRootPos(pRoot, nowQpc)) || mc::retained::ReadRtLocalPedRootPos(pRoot, nowQpc))) {
			const float dx = dbgTgt[0] - pRoot[0], dy = dbgTgt[1] - pRoot[1];
			pedDrf = sqrtf(dx * dx + dy * dy) * 100.0f;
		}
		constexpr float kR2D = 57.29577951308232f;
		const bool trAct = useSub && sub.tr.active;
		DebugDeepRenderCamSample dr{ frameId, nowQpc, useSub ? sub.publishQpc : s.publishQpc, useSub ? sub.mode : s.mode,
			s.snapped, useSub, trAct || (cMGain < 0.99f && !cMouseIgn), trAct, cMouseIgn, alpha, uCam, yaw, pitch,
			liveDx, liveDy, (cScYaw >= 0.0f) ? 1.0f : -1.0f, liveDYaw * kR2D, cNmYaw * kR2D,
			trAct ? (sub.tr.entryYawOff * kR2D) : 0.0f, { pos[0], pos[1], pos[2] }, pedDrf };
		DebugDeepRecordRenderCam(dr);
	}
	if (IsCameraDebugRecording()) {
		CamDbgRndSample dr{}; dr.nowQpc = nowQpc; dr.publishQpc = s.publishQpc; dr.simPeriodQpc = s.simPeriodQpc;
		dr.frameId = frameId; dr.mode = s.mode; dr.snapped = s.snapped ? 1u : 0u; dr.hasTarget = s.hasTarget ? 1u : 0u;
		dr.alpha = alpha; dr.u = uCam; dr.liveDx = liveDx; dr.liveDy = liveDy;
		dr.liveDYaw = liveDYaw; dr.liveDPitch = liveDPitch; dr.effLiveDPitch = effLiveDPitch; dr.nonMouseDPit = cNmPit;
		dr.outYaw = yaw; dr.outPitch = pitch; dr.outRoll = roll; memcpy(dr.outPos, pos, 12); dr.projScale = outProjScale; dr.radarDYaw = outRadarDYaw;
		CameraDebugRecordRender(dr);
	}
	if (!isfinite(outSubTickAlpha) || !isfinite(outProjScale) || !isfinite(outRadarDYaw)) return false;
	if (++m_rtCamAppliedBatch >= 64u) { Diag().camApplied.fetch_add(m_rtCamAppliedBatch, std::memory_order_relaxed); m_rtCamAppliedBatch = 0u; }
	return true;
}

template <class T>
static void FillCamDbgHdr(CamDbgHeaderInfo &hdr, bool yPatched, const T *cal)
{
	hdr.yPatchedToX = yPatched;
	SafeReadBytes(reinterpret_cast<const void *>(gta::kMouseAccelHorz), &hdr.accelH, 4); SafeReadBytes(reinterpret_cast<const void *>(gta::kMouseAccelVert), &hdr.accelV, 4);
	SafeReadBytes(reinterpret_cast<const void *>(gta::kMousePointerXInvert), &hdr.xInv, 1); SafeReadBytes(reinterpret_cast<const void *>(gta::kMousePointerYInvert), &hdr.yInv, 1);
	hdr.cal4Yaw = cal[4].scaleYaw; hdr.cal4Pitch = cal[4].scalePitch; hdr.cal4YH = cal[4].yawHits; hdr.cal4PH = cal[4].pitchHits;
	hdr.cal53Yaw = cal[53].scaleYaw; hdr.cal53Pitch = cal[53].scalePitch; hdr.cal53YH = cal[53].yawHits; hdr.cal53PH = cal[53].pitchHits;
}
bool Camera1000Hz::ToggleDebugCapture(uint32_t durationSec) { CamDbgHeaderInfo h{}; FillCamDbgHdr(h, m_yPatchedToX, m_calib); return CameraDebugToggle(durationSec, h); }
void Camera1000Hz::PollDebugCapture() { if (!IsCameraDebugRecording()) return; CamDbgHeaderInfo h{}; FillCamDbgHdr(h, m_yPatchedToX, m_calib); CameraDebugPoll(h); }

} // namespace mc::input

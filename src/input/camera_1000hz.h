// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#pragma once

#include <algorithm>
#include <atomic>
#include <d3d9.h>
#include <math.h>
#include <stdint.h>

namespace mc::input {

// C1-smooth asymptotic extrapolation beyond alpha=1.0 (approaches 1.35 instead of slamming a hard 1.12 brick wall).
inline float MapSmoothAlpha(float rawA)
{
	if (rawA <= 0.0f) return 0.0f;
	if (rawA <= 1.0f) return rawA;
	constexpr float kMaxExtrap = 0.35f;
	const float ex = (rawA - 1.0f < 6.0f) ? (rawA - 1.0f) : 6.0f;
	return 1.0f + kMaxExtrap * (1.0f - expf(-ex / kMaxExtrap));
}

inline bool IsVehicleTarget(int16_t mode)
{
	return mode == 3 || mode == 18 || mode == 22;
}

inline bool ShouldSnapCameraPosition(float distanceSq, float simDtMs, int16_t mode,
                                     const void *targetRoot, const void *snappedVehicle)
{
	// Capture and Present sample different intervals. Never rewind a target whose root already snapped.
	if (snappedVehicle && targetRoot == snappedVehicle && IsVehicleTarget(mode)) return true;
	const float maxD = (std::clamp)(0.25f * simDtMs, 12.0f, 60.0f);
	return distanceSq > maxD * maxD;
}

struct WorldHandoff {
	float u = 0.0f;
	bool clearHistory = false;

	void Update(float raw, int64_t dt, int64_t onTargetHi, int64_t freq)
	{
		// A 40 ms stall can disappear in the telemetry average. A scheduled 20 Hz tick is still on time.
		const bool stalled = freq > 0 && dt > onTargetHi && dt > freq / 25;
		// MotionTracker cannot carry a delta on the tick following a history reset.
		u = (stalled || clearHistory || raw <= 0.0f) ? 0.0f : (raw > 0.98f ? 0.98f : raw);
		clearHistory = stalled;
	}

	float EntityU() const { return clearHistory ? -1.0f : u; }
	float TargetU(int16_t mode, float raw) const { return IsVehicleTarget(mode) ? u : raw; }
};

// Vehicle motion stops at the current pose on late frames. Use the same limit for
// the camera target and its next handoff, independently of aim and orbit smoothing.
inline void InterpolateCameraTarget(int16_t mode, const float prev[3], const float curr[3], float u, float out[3])
{
	if (u < 0.0f && IsVehicleTarget(mode)) u = 0.0f;
	for (int i = 0; i < 3; ++i)
		out[i] = curr[i] + (prev[i] - curr[i]) * u;
}

// Exact double-precision camera world position from a D3D9 View matrix: camPos = -t * R^-1 (Cramer's rule).
// Never assumes R is orthonormal (R^T == R^-1): even 1e-4 float32 drift in RwMatrixInvert (cLen=0.9999)
// causes 0.50-0.72m position jumps at 3500m from origin when using -t * R^T!
inline void ExtractViewCamPos(const D3DMATRIX &v, float outPos[3])
{
	const double r0x = v._11, r0y = v._21, r0z = v._31;
	const double r1x = v._12, r1y = v._22, r1z = v._32;
	const double r2x = v._13, r2y = v._23, r2z = v._33;
	const double c12x = r1y * r2z - r1z * r2y, c12y = r1z * r2x - r1x * r2z, c12z = r1x * r2y - r1y * r2x;
	const double c20x = r2y * r0z - r2z * r0y, c20y = r2z * r0x - r2x * r0z, c20z = r2x * r0y - r2y * r0x;
	const double c01x = r0y * r1z - r0z * r1y, c01y = r0z * r1x - r0x * r1z, c01z = r0x * r1y - r0y * r1x;
	const double det = r0x * c12x + r0y * c12y + r0z * c12z;
	if (det > 1e-9 || det < -1e-9) {
		const double inv = -1.0 / det;
		const double tx = v._41, ty = v._42, tz = v._43;
		outPos[0] = static_cast<float>((tx * c12x + ty * c20x + tz * c01x) * inv);
		outPos[1] = static_cast<float>((tx * c12y + ty * c20y + tz * c01y) * inv);
		outPos[2] = static_cast<float>((tx * c12z + ty * c20z + tz * c01z) * inv);
	} else {
		outPos[0] = -(v._41 * v._11 + v._42 * v._12 + v._43 * v._13);
		outPos[1] = -(v._41 * v._21 + v._42 * v._22 + v._43 * v._23);
		outPos[2] = -(v._41 * v._31 + v._42 * v._32 + v._43 * v._33);
	}
}

// Zero-Latency Spherical Orbit Camera Interpolator:
// - Decomposes camera into exact World-Z (yaw, pitch, roll) + yaw-aligned 3rd-person orbit offset around CamTargetEntity
//   so horizontal mouse motion has 0.0 deg vertical bobbing, 0.0 roll wobble, and 0.0 chord zoom.
// - Applies live 1000 Hz RawInput mouse deltas on top of C0-continuous non-mouse interpolation (< 1 ms mouse lag even at 20 Hz Sim)
//   with per-mode automatic sensitivity calibration (works with any sensfix/DPI/FOV).
class Camera1000Hz {
public:
	static Camera1000Hz &Instance();

	bool Install();
	bool InstallNativeButtons();
	void Shutdown();

	// [SimThread] Called once per Sim tick when the frame's View/Proj matrices are sealed.
	void PublishSimView(const D3DMATRIX &simView, const D3DMATRIX &simProj, uint64_t frameId, int64_t simPeriodQpc, const void *snappedVehicle);
	// [SimThread] Called after each subtick (or post-CGame::Process pre-render) so camera orientation & transition gain stay <2ms fresh!
	void PublishSubtickCamera(int64_t subtickPeriodQpc, bool preRender = false);

	// [RenderThread] Computes zero-lag live View matrix, sub-tick alpha [0..1], FOV proj scale & radar delta yaw.
	bool BuildLiveView(D3DMATRIX &outView, float &outSubTickAlpha, float &outProjScale, float &outRadarDYaw,
	                   int64_t nowQpc, uint64_t frameId) const;
	// [RenderThread] exact evalQpc used by the most recent BuildLiveView() call (locks Ped/Car/Weapon to Camera phase).
	int64_t LastRtEvalQpc() const { return m_rtLastEvalQpc; }
	bool    MatchesRtVehiclePose(int64_t nowQpc, int64_t pubQpc) const
	{
		return nowQpc == m_rtLastEvalQpc && pubQpc > 0 && pubQpc == m_rtVehiclePubQpc;
	}
	bool    LastRtSnapped() const { return m_rtLastSnapped; }
	bool    LastRtSnapFallback() const { return m_rtLastSnapFallback; }
	// [SimThread] exact publishQpc / adaptive periodQpc of latest Sim or Subtick camera publish (locks LocalLivePose phase).
	int64_t LastSimPublishQpc() const { return m_prevSnap.publishQpc; }
	bool    LastSimSnapped() const { return m_prevSnap.snapped; }
	int64_t LastSubPublishQpc() const { return m_subLast.valid ? m_subLast.publishQpc : 0; }
	int64_t LastSubPeriodQpc() const { return m_subLast.valid ? m_subLast.periodQpc : 0; }
	bool    LastSubSnapped() const { return m_subLast.valid && m_subLast.snapped; }

	// [SimThread] Hook callback immediately after CPad::UpdateMouse drains DirectInput8.
	void    OnPadUpdateMouse();
	void    NotifySimTickStarted();
	void    SetFrameHasMovingEntities(bool hasMotion) { m_frameHasMotion = hasMotion; }
	bool    LastSubTickAllowed() const { return m_lastAllowed; }
	bool    LastSimTickRotated() const { return m_lastTickRotated; }
	void    SetUiCursorActive(bool active) { m_uiCursorActive.store(active, std::memory_order_relaxed); }
	bool    LastMouseIgnored() const { return m_prevSnap.mouseIgnored; }
	bool    IsPadMouseBlocked() const { return m_padMouseBlocked.load(std::memory_order_relaxed); }
	int16_t LastMode() const { return m_lastMode; }
	WorldHandoff LastWorldHandoff() const { return m_worldHandoff; }
	static bool  IsAimingYawLockMode(int16_t m) { return m == 53 || m == 55 || m == 7 || m == 8 || m == 51; }
	static float ComputeTransitionMouseGain(const uint8_t *camBase, const uint8_t *cam, float stepMs, float *outPitchGain = nullptr);
	struct TransEvalParams {
		bool     active       = false;
		uint32_t startMs      = 0u;
		uint32_t durMs        = 0u;
		uint32_t durTgtMs     = 0u;
		float    elapsedMs    = 0.0f;
		float    stopMove     = 0.0f;
		float    stopCatch    = 1.0f;
		float    stopMoveTgt  = 0.0f;
		float    stopCatchTgt = 1.0f;
		float    src0[3]{};
		float    tgt0[3]{};
		float    src1[3]{};
		float    tgt1[3]{};
		float    baseEvalYaw   = 0.0f;
		float    baseEvalPitch = 0.0f;
		float    baseW         = 0.0f;
		float    entryYawOff   = 0.0f;
		float    entryPitchOff = 0.0f;
	};
	static bool  EvalGtaTransition(const TransEvalParams &tr, float rawLiveDYaw, float rawLiveDPitch, float dtMs,
	                               float &outYaw, float &outPitch, float &outW);
	static float EvalTransitionEntryDecay(const TransEvalParams &tr, float dtMs, float w)
	{
		const float d = (dtMs < 0.0f) ? 0.0f : ((dtMs > 60.0f) ? 60.0f : dtMs);
		const float t = (tr.elapsedMs + d > 0.0f) ? (tr.elapsedMs + d) : 0.0f;
		return (1.0f - w) * expf(-t * (1.0f / 55.0f));
	}
	bool    IsSimAimingYawLocked() const;
	void    ReadRtLocalAim(float out[4]) const { memcpy(out, m_rtLocalAim, 16); }
	bool    IsRtLocalAiming() const { return m_rtLocalAimActive; }
	void    ResetRtLocalAim() const { m_rtLocalAim[0] = m_rtLocalAim[1] = m_rtLocalAim[2] = 0.0f; m_rtLocalAim[3] = 1.0f; m_rtLocalAimActive = false; }

	// [SimThread] On-demand /mc debug camera+subtick trace capture -> ModernCore_camdebug.log.
	bool ToggleDebugCapture(uint32_t durationSec = 8u);
	void PollDebugCapture();

private:
	Camera1000Hz() = default;

	static constexpr uint32_t kRingSlots  = 4u;
	static constexpr uint32_t kMaxCamMode = 80u;

	struct CalibAxisTrack {
		float   candVal    = 0.0f;
		uint8_t candStreak = 0;
	};

	struct CalibEntry {
		float          scaleYaw   = 0.0f;
		float          scalePitch = 0.0f;
		float          lastAccelH = 0.0f;
		float          lastAccelV = 0.0f;
		uint32_t       yawHits    = 0;
		uint32_t       pitchHits  = 0;
		CalibAxisTrack yawTrack{};
		CalibAxisTrack pitchTrack{};
		uint8_t        xInv       = 0;
		uint8_t        yInv       = 1;
		bool           seeded     = false;
		bool           empSeeded  = false;
	};

	struct Snapshot {
		D3DMATRIX currView{};
		float     currPos[3]        = {};
		float     prevPos[3]        = {};
		float     currTargetPos[3]  = {};
		float     prevTargetPos[3]  = {};
		float     localOffCurr[3]   = {};
		float     localOffPrev[3]   = {};
		float     pivotZ            = 0.0f;
		float     currYaw           = 0.0f;
		float     currPitch         = 0.0f;
		float     currRoll          = 0.0f;
		float     nonMouseDYaw      = 0.0f;
		float     nonMouseDPitch    = 0.0f;
		float     nonMouseDRoll     = 0.0f;
		float     scaleYaw          = 0.0f;
		float     scalePitch        = 0.0f;
		float     fovScale           = 1.0f;
		float     liveMouseGain      = 1.0f;
		float     liveMouseGainPitch = 1.0f;
		float     prevProjY         = 0.0f;
		float     currProjY         = 0.0f;
		int32_t   baseRawX          = 0;
		int32_t   baseRawY          = 0;
		bool      flipRight         = false;
		bool      hasTarget         = false;
		bool      isFirstPerson     = false;
		int16_t   mode              = 0;
		int8_t    pitchClampDir     = 0;
		bool      subTickAllowed    = false;
		bool      mouseIgnored      = false;
		bool      snapped           = true;
		uint64_t  frameId           = 0;
		int64_t   publishQpc        = 0;
		int64_t   simPeriodQpc      = 1;
	};

	struct SubCamState {
		uint64_t baseFrameId    = 0;
		int64_t  publishQpc     = 0;
		int64_t  periodQpc      = 1;
		float    currYaw        = 0.0f;
		float    currPitch      = 0.0f;
		float    currRoll       = 0.0f;
		float    nonMouseDYaw   = 0.0f;
		float    nonMouseDPitch = 0.0f;
		float    nonMouseDRoll  = 0.0f;
		float    currTargetPos[3]{};
		float    prevTargetPos[3]{};
		float    localOffCurr[3]{};
		float    localOffPrev[3]{};
		float    pivotZ         = 0.0f;
		float    scaleYaw       = 0.0f;
		float    scalePitch     = 0.0f;
		float    fovScale           = 1.0f;
		float    prevFovScale       = 1.0f;
		float    liveMouseGain      = 1.0f;
		float    liveMouseGainPitch = 1.0f;
		int32_t  baseRawX       = 0;
		int32_t  baseRawY       = 0;
		int16_t  mode           = 0;
		int8_t   pitchClampDir  = 0;
		bool     mouseIgnored   = false;
		bool     valid          = false;
		bool     snapped        = false;
		TransEvalParams tr{};
	};

	static bool  IsWhitelistedMode(int16_t mode);
	static bool  IsFirstPersonMode(int16_t mode);
	void         SeedModeCalibration(int16_t mode, CalibEntry &c) const;
	bool        ReadSubCamLockFree(SubCamState &out, int64_t latchLivePoseQpc = 0) const;
	void         FinalizeSubtickHandoff(Snapshot &next, uint64_t frameId, int64_t originQpc, int64_t usePeriod, bool allow, bool inTransition, bool lmbHeld);

	// 4-slot per-frameId seqlock ring (plain MOV acquire loads on x86, zero LOCK prefixes)
	mutable std::atomic<uint32_t> m_slotSeq[kRingSlots]{};
	Snapshot                      m_snaps[kRingSlots]{};
	mutable std::atomic<uint32_t> m_subCamSeq{ 0u };
	SubCamState                   m_subCam{};
	SubCamState                   m_subLast{}; // [SimThread] latest 500Hz subtick camera state
	bool                          m_subCamUsed        = false;
	bool                          m_preRenderSubPub   = false;
	bool                          m_camMatrixVerified = false;
	// Generation counter incremented by MainThread on Install()/Shutdown() to invalidate [RenderThread] cache race-free
	std::atomic<uint32_t>         m_cacheGen{ 0u };
	// [RenderThread]-only snapshot cache & telemetry batching
	mutable uint32_t              m_rtCachedGen       = UINT32_MAX;
	mutable uint64_t              m_rtCachedFrameId   = UINT64_MAX;
	mutable Snapshot              m_rtCachedSnap{};
	mutable uint32_t              m_rtCamAppliedBatch = 0u;
	mutable int64_t               m_rtVehiclePubQpc  = 0; // [RenderThread]
	mutable int64_t               m_rtLastEvalQpc     = 0;
	mutable bool                  m_rtLastSnapped      = false;
	mutable bool                  m_rtLastSnapFallback = false;
	Snapshot              m_prevSnap{}; // [SimThread]
	CalibEntry            m_calib[kMaxCamMode]{};
	const void           *m_prevTargetEnt   = nullptr;
	int16_t               m_prevMode        = -1;
	bool                  m_prevInTransition = false;
	bool                  m_lastAllowed     = false;
	bool                  m_lastTickRotated = false;
	std::atomic<bool>     m_uiCursorActive{ false };
	std::atomic<bool>     m_padMouseBlocked{ false };
	int32_t               m_padZeroRawAccum = 0;
	int16_t               m_lastMode        = 0;
	bool                  m_hasPrev         = false;
	bool                  m_installed       = false;
	bool                  m_yPatchedToX        = false;
	bool                  m_vanillaDInputMouse = true;
	bool                  m_verifiedRawParityX    = false;
	bool                  m_verifiedRawParityY    = false;
	uint8_t               m_rawParityXStreak      = 0;
	uint8_t               m_rawParityYStreak      = 0;
	int8_t                m_rawParityYSign        = 0; // +1 normal, -1 negated Y (e.g. mousefix.asi)
	bool                  m_camStillIgnored       = false;
	bool                  m_lastSubWasPreRender   = false;
	uint32_t              m_subPrevTimeMs         = 0;
	int64_t               m_preRenderGapEmaQpc    = 0;
	int64_t               m_qpcFreq               = 10000000LL;
	bool                  m_frameHasMotion  = false;
	bool                  m_hasBaseRaw      = false;
	bool                  m_tickLmbHeld     = false;
	bool                  m_tickRmbHeld     = false;
	bool                  m_tickClickValid   = false;
	bool                  m_tickClickHasFire = false;
	int32_t               m_tickClickRawX    = 0;
	int32_t               m_tickClickRawY    = 0;
	int32_t               m_tickClickPostDx  = 0;
	int64_t               m_tickClickQpc     = 0;
	int64_t               m_tickClickPadQpc  = 0;
	float                 m_tickClickFireYaw = 0.0f;
	float                 m_tickClickFirePit = 0.0f;
	float                 m_tickClickLiveYaw = 0.0f;
	float                 m_tickClickLivePit = 0.0f;
	float                 m_tickClickPostDrf = 0.0f;
	bool                  m_tickClickHasLive = false;
	float                 m_tickGtaDx       = 0.0f;
	float                 m_tickGtaDy       = 0.0f;
	int32_t               m_baseRawX        = 0;
	int32_t               m_baseRawY        = 0;
	int32_t               m_tickBaseRawX    = 0;
	int32_t               m_tickBaseRawY    = 0;
	int32_t               m_tickConsumedDx  = 0;
	int32_t               m_tickConsumedDy  = 0;
	int32_t               m_prevRawX        = 0;
	int32_t               m_prevRawY        = 0;
	int32_t               m_tickRawDx       = 0;
	int32_t               m_tickRawDy       = 0;
	int32_t               m_tickBaseLagX    = 0;
	int32_t               m_tickBaseLagY    = 0;
	bool                  m_tickBaseFb      = false;
	int64_t               m_emaPeriodQpc     = 0;
	int64_t               m_prevSpanQpc      = 0;
	int64_t               m_lastNomPeriodQpc = 0;
	int64_t               m_prevPublishQpc   = 0;
	int64_t               m_interpOriginQpc  = 0;
	int64_t               m_subEmaPeriodQpc  = 0;
	int64_t               m_subPrevSpanQpc   = 0;
	uint8_t               m_subNomLockStreak = 0;
	uint8_t               m_subSlowStreak    = 0;
	uint8_t               m_nomLockStreak    = 0;
	uint8_t               m_slowStreak       = 0;
	WorldHandoff          m_worldHandoff{}; // [SimThread]
	volatile long         m_simTickId        = 0;
	volatile long         m_lastMouseTickId = -1;
	mutable float         m_rtLocalAim[4]    = { 0.0f, 0.0f, 0.0f, 1.0f };
	mutable bool          m_rtLocalAimActive = false;
};

} // namespace mc::input

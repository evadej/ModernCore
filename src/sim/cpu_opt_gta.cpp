// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#include "cpu_opt_gta.h"

#include "../core/config.h"
#include "../core/debug_session.h"
#include "../core/gta_addrs.h"
#include "../core/job_system.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/rw_types.h"
#include "../core/sentinel.h"
#include "../retained/leaf_capture.h"

#include <algorithm>
#include <atomic>
#include <immintrin.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <vector>
#include <windows.h>
#include <mmsystem.h>

namespace mc::sim {

namespace {

struct Vec3 {
	float x;
	float y;
	float z;
};

using StoreStaticShadowFn = bool(__cdecl *)(
	uint32_t id, uint8_t type, void *tex, const Vec3 *coors,
	float fwdX, float fwdY, float sideX, float sideY,
	int16_t brightness, uint8_t red, uint8_t green, uint8_t blue,
	float shadowDepth, float texScale, float maxDist,
	bool bFromTree, float margin);

constexpr uintptr_t kStoreStaticShadow   = 0x70BA00u;
constexpr uintptr_t kRenderStaticShadows = 0x708300u;
constexpr uintptr_t kTimeMsAddr          = 0xB7CB84u;

constexpr uintptr_t kOcclusionProcess    = 0x7201C0u;
constexpr uintptr_t kIsEntityOccluded    = 0x71FAE0u;
constexpr uintptr_t kNumActiveOccluders  = 0xC73CC0u;
constexpr uintptr_t kUpdateAtomicDnCols  = 0x5D6850u;
constexpr uintptr_t kExtraVertColOffAddr = 0x8D12BCu;
constexpr uintptr_t kRpGeometryLockAddr  = 0x74C7D0u;
constexpr uintptr_t kRpGeometryUnlockAddr = 0x74C800u;

constexpr uint32_t kSets      = 512u;
constexpr uint32_t kWays      = 4u;
constexpr DWORD    kShadowTtl = 1000u;

struct EmptyShadowEntry {
	uint32_t id;
	float    x, y, z;
	float    fx, fy, sx, sy;
	float    depth;
	DWORD    expireMs;
	uint8_t  valid;
};

using IsEntityOccludedFn = bool(__fastcall *)(void *self, void *edx);
using RpGeomLockFn       = void *(__cdecl *)(void *geom, int32_t lockMode);
using RpGeomUnlockFn     = void *(__cdecl *)(void *geom);

StoreStaticShadowFn g_origStore          = nullptr;
IsEntityOccludedFn  g_origIsOccluded     = nullptr;
EmptyShadowEntry    g_cache[kSets][kWays]{};
bool                g_shadowInstalled    = false;
void (__cdecl *g_origOcclusionProcess)() = nullptr;
bool                g_dnVertColInstalled = false;
bool                g_dnVertColRetained  = true;
bool                g_dnVertColExtMod    = false;
uint8_t             g_dnHookJmp[5]{};

inline int32_t Rel32(const void *from, const void *to)
{
	return static_cast<int32_t>(reinterpret_cast<intptr_t>(to) - (reinterpret_cast<intptr_t>(from) + 5));
}

inline DWORD GtaTimeMs()
{
	return *reinterpret_cast<const volatile DWORD *>(kTimeMsAddr);
}

inline uint32_t HashId(uint32_t id)
{
	id ^= id >> 16;
	id *= 0x85EBCA6Bu;
	id ^= id >> 13;
	return id & (kSets - 1u);
}

bool __cdecl HkStoreStaticShadow(
	uint32_t id, uint8_t type, void *tex, const Vec3 *coors,
	float fwdX, float fwdY, float sideX, float sideY,
	int16_t brightness, uint8_t red, uint8_t green, uint8_t blue,
	float shadowDepth, float texScale, float maxDist,
	bool bFromTree, float margin)
{
	if (*reinterpret_cast<const volatile uint8_t *>(kRenderStaticShadows) == 0xC3u)
		return true;

	if (!coors || !g_origStore) {
		return g_origStore
			? g_origStore(id, type, tex, coors, fwdX, fwdY, sideX, sideY,
			              brightness, red, green, blue, shadowDepth, texScale, maxDist, bFromTree, margin)
			: true;
	}

	const DWORD now = GtaTimeMs();
	EmptyShadowEntry *set = g_cache[HashId(id)];
	int matchIdx = -1;
	int victimIdx = 0;
	DWORD oldestExpire = 0xFFFFFFFFu;

	for (int w = 0; w < static_cast<int>(kWays); ++w) {
		const EmptyShadowEntry &e = set[w];
		if (!e.valid) {
			if (victimIdx == 0 && oldestExpire != 0u) {
				victimIdx = w;
				oldestExpire = 0u;
			}
			continue;
		}
		if (e.id == id) {
			matchIdx = w;
			if (static_cast<int32_t>(e.expireMs - now) > 0 &&
			    fabsf(coors->x - e.x) < 0.15f &&
			    fabsf(coors->y - e.y) < 0.15f &&
			    fabsf(coors->z - e.z) < 0.50f &&
			    fabsf(fwdX - e.fx) < 0.05f &&
			    fabsf(fwdY - e.fy) < 0.05f &&
			    fabsf(sideX - e.sx) < 0.05f &&
			    fabsf(sideY - e.sy) < 0.05f &&
			    fabsf(shadowDepth - e.depth) < 0.10f) {
				return false;
			}
		} else if (oldestExpire != 0u) {
			if (static_cast<int32_t>(e.expireMs - now) <= 0) {
				victimIdx = w;
				oldestExpire = 0u;
			} else if (e.expireMs < oldestExpire) {
				victimIdx = w;
				oldestExpire = e.expireMs;
			}
		}
	}

	const bool ok = g_origStore(id, type, tex, coors, fwdX, fwdY, sideX, sideY,
	                            brightness, red, green, blue, shadowDepth, texScale, maxDist, bFromTree, margin);
	if (!ok) {
		EmptyShadowEntry &dst = set[(matchIdx >= 0) ? matchIdx : victimIdx];
		dst.id = id; dst.x = coors->x; dst.y = coors->y; dst.z = coors->z;
		dst.fx = fwdX; dst.fy = fwdY; dst.sx = sideX; dst.sy = sideY; dst.depth = shadowDepth;
		dst.expireMs = now + kShadowTtl + (((id >> 4) & 127u) * 4u); dst.valid = 1u;
	} else if (matchIdx >= 0) {
		set[matchIdx].valid = 0u;
	}
	return ok;
}

void __cdecl HkOcclusionProcess()
{
	// A replacement device may fall back to native D3D9 after an earlier D3D11 session.
	if (!g_cfg.occlusionOff) {
		g_origOcclusionProcess();
		return;
	}
	*reinterpret_cast<int32_t *>(kNumActiveOccluders) = 0;
}

bool __fastcall HkIsEntityOccluded(void *self, void *edx)
{
	if (*reinterpret_cast<const int32_t *>(kNumActiveOccluders) == 0) return false;
	return g_origIsOccluded ? g_origIsOccluded(self, edx) : false;
}

bool IsVanillaBuildingDnPipe(const rw::RxPipeline *pipe)
{
	if (!pipe || reinterpret_cast<uintptr_t>(pipe) < 0x10000u ||
	    pipe->pluginId != rw::kCustomBuildingDnPipeId || pipe->numNodes != 1u ||
	    reinterpret_cast<uintptr_t>(pipe->nodes) < 0x10000u) return false;
	const auto *privData = *reinterpret_cast<const uint8_t *const *>(static_cast<const uint8_t *>(pipe->nodes) + 0x14u);
	if (reinterpret_cast<uintptr_t>(privData) < 0x10000u) return false;
	auto isGtaCb = [](uintptr_t p) -> bool { return p == 0u || (p >= 0x00401000u && p < 0x00857000u); };
	const uintptr_t icb  = *reinterpret_cast<const uintptr_t *>(privData + 0x00u);
	const uintptr_t ricb = *reinterpret_cast<const uintptr_t *>(privData + 0x04u);
	const uintptr_t lcb  = *reinterpret_cast<const uintptr_t *>(privData + 0x08u);
	const uintptr_t rcb  = *reinterpret_cast<const uintptr_t *>(privData + 0x0Cu);
	return rcb == gta::kBuildingDnRenderCB && isGtaCb(icb) && isGtaCb(ricb) && isGtaCb(lcb);
}

void __cdecl HkUpdateAtomicVertCols(rw::RpAtomic *atomic, float dnBalance)
{
	if (!atomic || !atomic->geometry) return;
	rw::RpGeometry *geom = atomic->geometry;
	const int32_t extOff = *reinterpret_cast<const int32_t *>(kExtraVertColOffAddr);
	if (extOff <= 0) return;
	auto *ext = reinterpret_cast<rw::CDNGeomExtension *>(reinterpret_cast<uint8_t *>(geom) + extOff);
	ext->currentDNValue = dnBalance;

	const auto *nightCols = reinterpret_cast<const uint8_t *>(ext->nightColTable);
	const auto *dayCols   = reinterpret_cast<const uint8_t *>(ext->dayColTable);
	auto       *dstCols   = reinterpret_cast<uint8_t *>(geom->preLitLum);
	const int32_t nVerts  = geom->numVertices;
	if (!nightCols || !dayCols || !dstCols || nVerts <= 0) return;

	// Skip CPU lerp ONLY for atomics that will actually be captured by Retained GPU (vanilla BuildingDN pipeline,
	// non-native prelit geometry, <=65535 verts, no MatFX); custom pipelines (SkyGFX, Arizona VC) get live preLitLum.
	if (g_dnVertColRetained && g_cfg.retainedStatic && SentinelLevel() >= DegradeLevel::kL3CoupledRetained &&
	    mc::retained::IsBuildingDnRetainedActive() && IsVanillaBuildingDnPipe(atomic->pipeline) &&
	    (geom->flags & 0x03000000u) == 0u && (geom->flags & rw::kRpGeomPrelit) != 0u && nVerts <= 65535 &&
	    geom->mesh && geom->mesh->numMeshes > 0 && (geom->mesh->flags & rw::kRpMeshHeaderLinelist) == 0u) {
		bool hasMatFx = false;
		const rw::RpMesh *meshes = rw::FirstMesh(geom->mesh);
		for (uint16_t m = 0; m < geom->mesh->numMeshes; ++m) {
			const rw::RpMaterial *mat = meshes[m].material;
			if (!mat) continue;
			if (mat->pipeline != nullptr) { hasMatFx = true; break; }
			uint32_t passMask = 0;
			memcpy(&passMask, &mat->surfaceProps.specular, sizeof(passMask));
			if ((passMask & 0x1u) != 0u) { hasMatFx = true; break; }
		}
		if (!hasMatFx) return;
	}

	reinterpret_cast<RpGeomLockFn>(kRpGeometryLockAddr)(geom, 8);

	float t = dnBalance;
	if (t < 0.0f) t = 0.0f;
	else if (t > 1.0f) t = 1.0f;
	const uint16_t wNight = static_cast<uint16_t>(t * 256.0f + 0.5f);
	const uint16_t wDay   = static_cast<uint16_t>(256u - wNight);

	struct DnBlendCtx {
		const uint8_t *nightCols;
		const uint8_t *dayCols;
		uint8_t       *dstCols;
		uint16_t       wNight;
		uint16_t       wDay;
	} bctx{ nightCols, dayCols, dstCols, wNight, wDay };
	JobSystem::Instance().ParallelFor(static_cast<uint32_t>(nVerts), 4096u, [](uint32_t begin, uint32_t end, void *p) {
		const auto &c = *static_cast<const DnBlendCtx *>(p);
		const __m128i zero   = _mm_setzero_si128();
		const __m128i vwN    = _mm_set1_epi16(static_cast<short>(c.wNight));
		const __m128i vwD    = _mm_set1_epi16(static_cast<short>(c.wDay));
		const __m128i vRound = _mm_set1_epi16(128);
		uint32_t i = begin;
		for (; i + 4u <= end; i += 4u) {
			const size_t off = static_cast<size_t>(i) * 4u;
			const __m128i dn16 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(c.nightCols + off));
			const __m128i dd16 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(c.dayCols + off));
			const __m128i nLo = _mm_unpacklo_epi8(dn16, zero);
			const __m128i dLo = _mm_unpacklo_epi8(dd16, zero);
			const __m128i rLo = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(nLo, vwN), _mm_mullo_epi16(dLo, vwD)), vRound), 8);
			const __m128i nHi = _mm_unpackhi_epi8(dn16, zero);
			const __m128i dHi = _mm_unpackhi_epi8(dd16, zero);
			const __m128i rHi = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(nHi, vwN), _mm_mullo_epi16(dHi, vwD)), vRound), 8);
			_mm_storeu_si128(reinterpret_cast<__m128i *>(c.dstCols + off), _mm_packus_epi16(rLo, rHi));
		}
		for (; i < end; ++i) {
			const size_t off = static_cast<size_t>(i) * 4u;
			for (size_t ch = 0; ch < 4u; ++ch)
				c.dstCols[off + ch] = static_cast<uint8_t>((c.nightCols[off + ch] * c.wNight + c.dayCols[off + ch] * c.wDay + 128u) >> 8u);
		}
	}, &bctx);

	reinterpret_cast<RpGeomUnlockFn>(kRpGeometryUnlockAddr)(geom);
}

} // namespace

bool InstallStaticShadowCache()
{
	if (g_shadowInstalled) return true;
	if (!g_cfg.staticShadowCache) { LogInfo("StaticShadowCache: disabled in ModernCore.ini"); return false; }
	if (!IsGta10US()) { LogInfo("StaticShadowCache: non-1.0US exe - skipped"); return false; }
	if (GetModuleHandleA("ModernFpsBoost.asi") != nullptr) {
		LogInfo("StaticShadowCache: ModernFpsBoost.asi detected - skipped to avoid double hook");
		return false;
	}
	const auto *fn = reinterpret_cast<const uint8_t *>(kStoreStaticShadow);
	if (!IsReadableRange(fn, 5)) { LogWarn("StaticShadowCache: 0x%08X unreadable - skipped", static_cast<unsigned>(kStoreStaticShadow)); return false; }

	bool chained = false;
	if (fn[0] == 0xE9u) {
		int32_t prevRel = 0; memcpy(&prevRel, fn + 1, 4);
		g_origStore = reinterpret_cast<StoreStaticShadowFn>((kStoreStaticShadow + 5u) + static_cast<uintptr_t>(static_cast<intptr_t>(prevRel)));
		chained = true;
	} else if (fn[0] == 0xA1u && fn[1] == 0x3Cu && fn[2] == 0xF0u && fn[3] == 0xB6u && fn[4] == 0x00u) {
		auto *tr = static_cast<uint8_t *>(VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
		if (!tr) { LogWarn("StaticShadowCache: trampoline alloc failed - skipped"); return false; }
		memcpy(tr, fn, 5); tr[5] = 0xE9u;
		const int32_t backRel = Rel32(tr + 5, reinterpret_cast<const void *>(kStoreStaticShadow + 5u));
		memcpy(tr + 6, &backRel, 4); FlushInstructionCache(GetCurrentProcess(), tr, 10);
		g_origStore = reinterpret_cast<StoreStaticShadowFn>(tr);
	} else {
		LogInfo("StaticShadowCache: unexpected bytes at 0x70BA00 (%02X %02X %02X %02X %02X) - skipped", fn[0], fn[1], fn[2], fn[3], fn[4]);
		return false;
	}
	uint8_t jmp[5] = { 0xE9u, 0, 0, 0, 0 };
	const int32_t rel = Rel32(fn, reinterpret_cast<const void *>(&HkStoreStaticShadow));
	memcpy(jmp + 1, &rel, 4);
	if (!PatchBytes(kStoreStaticShadow, nullptr, jmp, 5)) { LogWarn("StaticShadowCache: PatchBytes(0x70BA00) failed"); return false; }
	g_shadowInstalled = true;
	LogInfo("StaticShadowCache: active on CShadows::StoreStaticShadow (chained=%d, ttl=%u ms)", chained ? 1 : 0, static_cast<unsigned>(kShadowTtl));
	return true;
}

bool InstallOcclusionOff()
{
	if (g_origOcclusionProcess) return true;
	if (!g_cfg.occlusionOff) { LogInfo("OcclusionOff: disabled in ModernCore.ini"); return false; }
	if (!IsGta10US()) { LogInfo("OcclusionOff: non-1.0US exe - skipped"); return false; }
	static constexpr uint8_t kExpect[14] = { 0x51, 0xA1, 0x14, 0x29, 0xB7, 0x00, 0x53, 0x55, 0x56, 0x57, 0x33, 0xFF, 0x3B, 0xC7 };
	if (!IsReadableRange(reinterpret_cast<const void *>(kOcclusionProcess), sizeof(kExpect)) ||
	    memcmp(reinterpret_cast<const void *>(kOcclusionProcess), kExpect, sizeof(kExpect)) != 0) {
		LogInfo("OcclusionOff: 0x7201C0 already patched or non-standard - skipped");
		return false;
	}
	// Preserve both whole instructions (push ecx, mov eax,[addr]) for a later native device.
	if (!PatchTrampoline(kOcclusionProcess, 6, kExpect, reinterpret_cast<void *>(&HkOcclusionProcess),
	                     reinterpret_cast<void **>(&g_origOcclusionProcess))) {
		LogWarn("OcclusionOff: could not hook 0x7201C0");
		return false;
	}
	// Also early-out CEntity::IsEntityOccluded (0x71FAE0) before it computes GetBoundCentre -> TransformFromObjectSpace.
	static constexpr uint8_t kExpectOcc[6] = { 0x81, 0xEC, 0xAC, 0x00, 0x00, 0x00 };
	const bool occFastOk = PatchTrampoline(kIsEntityOccluded, 6, kExpectOcc, reinterpret_cast<void *>(&HkIsEntityOccluded), reinterpret_cast<void **>(&g_origIsOccluded));
	LogInfo("OcclusionOff: 2004 PS2 CPU software occlusion disabled (IsEntityOccluded earlyOut=%d)", occFastOk ? 1 : 0);
	return true;
}

bool IsBuildingDnExternalMod() { return g_dnVertColExtMod; }

void RefreshBuildingDnExternalMod()
{
	if (!g_dnVertColExtMod && g_dnVertColInstalled &&
	    memcmp(reinterpret_cast<const void *>(kUpdateAtomicDnCols), g_dnHookJmp, 5) != 0) {
		g_dnVertColExtMod = true;
		DebugSessionSetDnExtMod(true);
		LogInfo("BuildingDnVertColOpt: late external hook on 0x5D6850 detected - switching to live preLitLum");
	}
}

bool InstallBuildingDnVertColOpt(bool retainedGpuActive)
{
	g_dnVertColRetained = retainedGpuActive;
	if (g_dnVertColInstalled) return true;
	if (!IsGta10US()) return false;

	static constexpr uint8_t kExpectDn[16] = {
		0x83, 0xEC, 0x28, 0x8B, 0x44, 0x24, 0x2C, 0xD9,
		0x44, 0x24, 0x30, 0x8B, 0x40, 0x18, 0x8B, 0x0D
	};
	if (!IsReadableRange(reinterpret_cast<const void *>(kUpdateAtomicDnCols), sizeof(kExpectDn)) ||
	    memcmp(reinterpret_cast<const void *>(kUpdateAtomicDnCols), kExpectDn, sizeof(kExpectDn)) != 0) {
		g_dnVertColExtMod = true;
		DebugSessionSetDnExtMod(true);
		LogInfo("BuildingDnVertColOpt: 0x5D6850 patched by external mod - using live preLitLum");
		return false;
	}

	uint8_t jmp[5] = { 0xE9u, 0, 0, 0, 0 };
	const int32_t rel = Rel32(reinterpret_cast<const void *>(kUpdateAtomicDnCols),
	                          reinterpret_cast<const void *>(&HkUpdateAtomicVertCols));
	memcpy(jmp + 1, &rel, 4);
	if (!PatchBytes(kUpdateAtomicDnCols, nullptr, jmp, 5)) {
		LogWarn("BuildingDnVertColOpt: PatchBytes(0x5D6850) failed");
		return false;
	}

	memcpy(g_dnHookJmp, jmp, 5);
	g_dnVertColInstalled = true;
	LogInfo("BuildingDnVertColOpt: 0x5D6850 hooked (CPU SSE2, retained skip=%d)", retainedGpuActive ? 1 : 0);
	return true;
}

namespace {

constexpr uintptr_t kGetModelInfoFromHashKeyAddr = 0x004C59B0u;
constexpr uintptr_t kGetModelInfoRangeAddr       = 0x004C5A20u;
constexpr uintptr_t kGetUppercaseKeyAddr         = 0x0053CF30u;

using GetUppercaseKeyFn = uint32_t(__cdecl *)(const char *);

struct ModelInfoHashIndex {
	static constexpr uint32_t kHashSize = 65536u;
	static constexpr uint32_t kHashMask = kHashSize - 1u;
	static constexpr int32_t  kEmpty    = -1;

	void *const *ptrs  = nullptr;
	int32_t      limit = 20000;
	bool         built = false;
	std::vector<int32_t> head;       // [kHashSize] -> first model index in bucket
	std::vector<int32_t> nextInBkt;  // [limit] -> next model index in bucket

	static inline uint32_t ReadKey(const void *mi)
	{
		return *reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(mi) + 4u);
	}

	static inline uint32_t HashKey(uint32_t k)
	{
		k ^= k >> 16u;
		k *= 0x85EBCA6Bu;
		k ^= k >> 13u;
		return k & kHashMask;
	}

	void SyncLiveTableMeta()
	{
		const auto *pGet = reinterpret_cast<const uint8_t *>(0x00403DA4u);
		if (pGet[0] == 0x8Bu && pGet[1] == 0x04u && pGet[2] == 0x85u) {
			uintptr_t arrAddr = 0; memcpy(&arrAddr, pGet + 3, 4);
			if (arrAddr >= 0x10000u && reinterpret_cast<void *const *>(arrAddr) != ptrs) {
				ptrs = reinterpret_cast<void *const *>(arrAddr); built = false;
			}
		} else {
			const auto *pMov = reinterpret_cast<const uint8_t *>(0x004C5A40u);
			if (pMov[0] == 0x8Bu && pMov[1] == 0x04u && pMov[2] == 0x8Du) {
				uintptr_t arrAddr = 0; memcpy(&arrAddr, pMov + 3, 4);
				if (arrAddr >= 0x10000u && reinterpret_cast<void *const *>(arrAddr) != ptrs) {
					ptrs = reinterpret_cast<void *const *>(arrAddr); built = false;
				}
			}
		}
		const auto *pCmp = reinterpret_cast<const uint8_t *>(0x004C59D1u);
		if (pCmp[0] == 0x81u && pCmp[1] == 0xF9u) {
			int32_t lim = 0; memcpy(&lim, pCmp + 2, 4);
			if (lim >= 20000 && lim <= 524288 && lim != limit) { limit = lim; built = false; }
		}
	}

	void Rebuild()
	{
		SyncLiveTableMeta();
		const int32_t cap = limit;
		if (!ptrs || cap <= 0 || cap > 524288) return;
		head.assign(kHashSize, kEmpty);
		nextInBkt.assign(static_cast<size_t>(cap), kEmpty);
		for (int32_t i = cap - 1; i >= 0; --i) {
			const void *mi = ptrs[i];
			if (reinterpret_cast<uintptr_t>(mi) < 0x10000u) continue;
			const uint32_t b = HashKey(ReadKey(mi));
			nextInBkt[static_cast<size_t>(i)] = head[b];
			head[b] = i;
		}
		built = true;
	}

	void *LookupRange(uint32_t key, int32_t minIdx, int32_t maxIdx, int32_t *outIdx)
	{
		SyncLiveTableMeta();
		if (!built) Rebuild();
		if (!ptrs || limit <= 0) return nullptr;
		if (minIdx < 0) minIdx = 0;
		const int32_t hi = (std::min)(maxIdx, limit - 1);
		if (minIdx > hi) return nullptr;
		if (built && static_cast<int32_t>(nextInBkt.size()) >= limit) {
			for (int32_t idx = head[HashKey(key)]; idx != kEmpty; idx = nextInBkt[static_cast<size_t>(idx)]) {
				if (idx >= minIdx && idx <= hi) {
					void *mi = ptrs[idx];
					if (reinterpret_cast<uintptr_t>(mi) >= 0x10000u && ReadKey(mi) == key) { if (outIdx) *outIdx = idx; return mi; }
				}
				if (idx > hi) break;
			}
		}
		// Exact coherent fallback on hash miss (zero blind window for dynamically added/replaced models).
		SyncLiveTableMeta();
		const int32_t liveHi = (std::min)(maxIdx, limit - 1);
		for (int32_t i = minIdx; i <= liveHi; ++i) {
			void *mi = ptrs[i];
			if (reinterpret_cast<uintptr_t>(mi) >= 0x10000u && ReadKey(mi) == key) { Rebuild(); if (outIdx) *outIdx = i; return mi; }
		}
		return nullptr;
	}
};

ModelInfoHashIndex g_miIndex{};
bool               g_miHashInstalled = false;

void *__cdecl HkGetModelInfoRange(const char *name, int32_t minIndex, int32_t maxIndex)
{
	if (!name || !g_miIndex.ptrs)
		return nullptr;
	const uint32_t key = reinterpret_cast<GetUppercaseKeyFn>(kGetUppercaseKeyAddr)(name);
	return g_miIndex.LookupRange(key, minIndex, maxIndex, nullptr);
}

void *__cdecl HkGetModelInfoFromHashKey(uint32_t key, int32_t *outIndex)
{
	if (!g_miIndex.ptrs)
		return nullptr;
	return g_miIndex.LookupRange(key, 0, g_miIndex.limit - 1, outIndex);
}

} // namespace

bool InstallModelInfoHashOpt()
{
	if (g_miHashInstalled)
		return true;
	if (!IsGta10US())
		return false;

	// Verify 0x4C5A20 prologue + FLA-patched mov eax, [ms_modelInfoPtrs + ecx*4] at 0x4C5A40 (8B 04 8D <imm32>).
	static constexpr uint8_t kExpectRange[11] = {
		0x8B, 0x44, 0x24, 0x04, 0x56, 0x50, 0xE8, 0x05, 0x75, 0x07, 0x00
	};
	const auto *pRange = reinterpret_cast<const uint8_t *>(kGetModelInfoRangeAddr);
	const auto *pMov   = reinterpret_cast<const uint8_t *>(0x004C5A40u);
	if (!IsReadableRange(pRange, 0x38u) ||
	    memcmp(pRange, kExpectRange, sizeof(kExpectRange)) != 0 ||
	    pMov[0] != 0x8Bu || pMov[1] != 0x04u || pMov[2] != 0x8Du) {
		LogInfo("ModelInfoHashOpt: 0x4C5A20 pattern mismatch - skipped");
		return false;
	}

	uintptr_t arrAddr = 0;
	memcpy(&arrAddr, pMov + 3, 4);
	if (arrAddr < 0x10000u || !IsReadableRange(reinterpret_cast<const void *>(arrAddr), 1024u)) {
		LogWarn("ModelInfoHashOpt: invalid ms_modelInfoPtrs=0x%08X - skipped", static_cast<unsigned>(arrAddr));
		return false;
	}

	// Read FLA-patched model limit from 0x4C59D1 (81 F9 <limit>) if present, else default 20000.
	int32_t modelLimit = 20000;
	const auto *pCmp = reinterpret_cast<const uint8_t *>(0x004C59D1u);
	if (IsReadableRange(pCmp, 6) && pCmp[0] == 0x81u && pCmp[1] == 0xF9u) {
		int32_t patchedLim = 0;
		memcpy(&patchedLim, pCmp + 2, 4);
		if (patchedLim >= 20000 && patchedLim <= 524288)
			modelLimit = patchedLim;
	}

	g_miIndex.ptrs  = reinterpret_cast<void *const *>(arrAddr);
	g_miIndex.limit = modelLimit;

	uint8_t jmp[5] = { 0xE9u, 0, 0, 0, 0 };
	int32_t rel = Rel32(pRange, reinterpret_cast<const void *>(&HkGetModelInfoRange));
	memcpy(jmp + 1, &rel, 4);
	if (!PatchBytes(kGetModelInfoRangeAddr, nullptr, jmp, 5))
		return false;

	bool hashKeyOk = false;
	static constexpr uint8_t kExpectHashKey[7] = { 0x8B, 0x54, 0x24, 0x04, 0x33, 0xC9, 0xEB };
	const auto *pHK = reinterpret_cast<const uint8_t *>(kGetModelInfoFromHashKeyAddr);
	if (IsReadableRange(pHK, 0x30u) && memcmp(pHK, kExpectHashKey, sizeof(kExpectHashKey)) == 0) {
		rel = Rel32(pHK, reinterpret_cast<const void *>(&HkGetModelInfoFromHashKey));
		memcpy(jmp + 1, &rel, 4);
		hashKeyOk = PatchBytes(kGetModelInfoFromHashKeyAddr, nullptr, jmp, 5);
	}

	g_miHashInstalled = true;
	LogInfo("ModelInfoHashOpt: O(1) hash active (range=1 hashKey=%d ptrs=0x%08X limit=%d)",
	        hashKeyOk ? 1 : 0, static_cast<unsigned>(arrAddr), modelLimit);
	return true;
}

namespace {

using RegOpenKeyExAFn = LSTATUS(WINAPI *)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
using RegOpenKeyExWFn = LSTATUS(WINAPI *)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY);
RegOpenKeyExAFn   g_origDsoundRegOpenKeyExA = nullptr;
RegOpenKeyExWFn   g_origDsoundRegOpenKeyExW = nullptr;
RegOpenKeyExWFn   g_origAudioSesRegOpenKeyExW = nullptr;
std::atomic<int>  g_dsoundAplState{ 0 };  // 0=uninit, 1=missing, 2=exists
std::atomic<int>  g_dsoundLeapState{ 0 }; // 0=uninit, 1=missing, 2=exists
std::atomic<int>  g_audioSesLeapState{ 0 };
bool              g_dsoundAplInstalled = false;

LSTATUS WINAPI HkDsoundRegOpenKeyExA(HKEY hKey, LPCSTR lpSubKey, DWORD ulOptions, REGSAM samDesired, PHKEY phkResult)
{
	if (lpSubKey) {
		std::atomic<int> *slot = nullptr;
		if (hKey == HKEY_LOCAL_MACHINE && _stricmp(lpSubKey, "SOFTWARE\\Microsoft\\APL") == 0)
			slot = &g_dsoundAplState;
		else if (hKey == HKEY_CURRENT_USER && _stricmp(lpSubKey, "Software\\Microsoft\\Multimedia\\LEAP") == 0)
			slot = &g_dsoundLeapState;
		if (slot) {
			const int st = slot->load(std::memory_order_acquire);
			if (st == 1) return ERROR_FILE_NOT_FOUND;
			if (st == 0 && g_origDsoundRegOpenKeyExA) {
				const LSTATUS res = g_origDsoundRegOpenKeyExA(hKey, lpSubKey, ulOptions, samDesired, phkResult);
				slot->store(res == ERROR_FILE_NOT_FOUND ? 1 : 2, std::memory_order_release);
				return res;
			}
		}
	}
	return g_origDsoundRegOpenKeyExA
		? g_origDsoundRegOpenKeyExA(hKey, lpSubKey, ulOptions, samDesired, phkResult)
		: ERROR_FILE_NOT_FOUND;
}

LSTATUS WINAPI HkDsoundRegOpenKeyExW(HKEY hKey, LPCWSTR lpSubKey, DWORD ulOptions, REGSAM samDesired, PHKEY phkResult)
{
	if (lpSubKey) {
		std::atomic<int> *slot = nullptr;
		if (hKey == HKEY_LOCAL_MACHINE && _wcsicmp(lpSubKey, L"SOFTWARE\\Microsoft\\APL") == 0)
			slot = &g_dsoundAplState;
		else if (hKey == HKEY_CURRENT_USER && _wcsicmp(lpSubKey, L"Software\\Microsoft\\Multimedia\\LEAP") == 0)
			slot = &g_dsoundLeapState;
		if (slot) {
			const int st = slot->load(std::memory_order_acquire);
			if (st == 1) return ERROR_FILE_NOT_FOUND;
			if (st == 0 && g_origDsoundRegOpenKeyExW) {
				const LSTATUS res = g_origDsoundRegOpenKeyExW(hKey, lpSubKey, ulOptions, samDesired, phkResult);
				slot->store(res == ERROR_FILE_NOT_FOUND ? 1 : 2, std::memory_order_release);
				return res;
			}
		}
	}
	return g_origDsoundRegOpenKeyExW
		? g_origDsoundRegOpenKeyExW(hKey, lpSubKey, ulOptions, samDesired, phkResult)
		: ERROR_FILE_NOT_FOUND;
}

LSTATUS WINAPI HkAudioSesRegOpenKeyExW(HKEY hKey, LPCWSTR lpSubKey, DWORD ulOptions, REGSAM samDesired, PHKEY phkResult)
{
	if (lpSubKey && hKey == HKEY_CURRENT_USER && _wcsicmp(lpSubKey, L"Software\\Microsoft\\Multimedia\\LEAP") == 0) {
		const int st = g_audioSesLeapState.load(std::memory_order_acquire);
		if (st == 1) return ERROR_FILE_NOT_FOUND;
		if (st == 0 && g_origAudioSesRegOpenKeyExW) {
			const LSTATUS res = g_origAudioSesRegOpenKeyExW(hKey, lpSubKey, ulOptions, samDesired, phkResult);
			g_audioSesLeapState.store(res == ERROR_FILE_NOT_FOUND ? 1 : 2, std::memory_order_release);
			return res;
		}
	}
	return g_origAudioSesRegOpenKeyExW
		? g_origAudioSesRegOpenKeyExW(hKey, lpSubKey, ulOptions, samDesired, phkResult)
		: ERROR_FILE_NOT_FOUND;
}

RegOpenKeyExWFn  g_origMmDevRegOpenKeyExW = nullptr;
std::atomic<int> g_mmDevLeapState{ 0 };

LSTATUS WINAPI HkMmDevRegOpenKeyExW(HKEY hKey, LPCWSTR lpSubKey, DWORD ulOptions, REGSAM samDesired, PHKEY phkResult)
{
	if (lpSubKey && hKey == HKEY_CURRENT_USER && _wcsicmp(lpSubKey, L"Software\\Microsoft\\Multimedia\\LEAP") == 0) {
		const int st = g_mmDevLeapState.load(std::memory_order_acquire);
		if (st == 1) return ERROR_FILE_NOT_FOUND;
		if (st == 0 && g_origMmDevRegOpenKeyExW) {
			const LSTATUS res = g_origMmDevRegOpenKeyExW(hKey, lpSubKey, ulOptions, samDesired, phkResult);
			g_mmDevLeapState.store(res == ERROR_FILE_NOT_FOUND ? 1 : 2, std::memory_order_release);
			return res;
		}
	}
	return g_origMmDevRegOpenKeyExW
		? g_origMmDevRegOpenKeyExW(hKey, lpSubKey, ulOptions, samDesired, phkResult)
		: ERROR_FILE_NOT_FOUND;
}

int HookIatRegOpenKeyEx(HMODULE hMod, RegOpenKeyExAFn hkA, RegOpenKeyExAFn *origA,
                        RegOpenKeyExWFn hkW, RegOpenKeyExWFn *origW)
{
	if (!hMod) return 0;
	auto *base = reinterpret_cast<uint8_t *>(hMod);
	const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
	if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0) return 0;
	const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS32 *>(base + dos->e_lfanew);
	if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
	const auto &impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
	if (impDir.VirtualAddress == 0u || impDir.Size == 0u) return 0;
	int mask = 0;
	const auto *imp = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(base + impDir.VirtualAddress);
	for (; imp->Name != 0u; ++imp) {
		if (!imp->OriginalFirstThunk || !imp->FirstThunk) continue;
		const auto *origThunk = reinterpret_cast<const IMAGE_THUNK_DATA32 *>(base + imp->OriginalFirstThunk);
		auto       *iatThunk  = reinterpret_cast<IMAGE_THUNK_DATA32 *>(base + imp->FirstThunk);
		for (; origThunk->u1.AddressOfData != 0u; ++origThunk, ++iatThunk) {
			if (IMAGE_SNAP_BY_ORDINAL32(origThunk->u1.Ordinal)) continue;
			const auto *byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(base + origThunk->u1.AddressOfData);
			const char *fnName = reinterpret_cast<const char *>(byName->Name);
			const bool isA = (hkA && origA && !(mask & 1) && strcmp(fnName, "RegOpenKeyExA") == 0);
			const bool isW = (hkW && origW && !(mask & 2) && strcmp(fnName, "RegOpenKeyExW") == 0);
			if (!isA && !isW) continue;
			DWORD oldProt = 0;
			if (!VirtualProtect(&iatThunk->u1.Function, sizeof(DWORD), PAGE_READWRITE, &oldProt)) continue;
			if (isA) {
				*origA = reinterpret_cast<RegOpenKeyExAFn>(static_cast<uintptr_t>(iatThunk->u1.Function));
				iatThunk->u1.Function = static_cast<DWORD>(reinterpret_cast<uintptr_t>(hkA));
				mask |= 1;
			} else {
				*origW = reinterpret_cast<RegOpenKeyExWFn>(static_cast<uintptr_t>(iatThunk->u1.Function));
				iatThunk->u1.Function = static_cast<DWORD>(reinterpret_cast<uintptr_t>(hkW));
				mask |= 2;
			}
			VirtualProtect(&iatThunk->u1.Function, sizeof(DWORD), oldProt, &oldProt);
		}
	}
	return mask;
}

} // namespace

bool InstallDsoundAplCache()
{
	if (g_dsoundAplInstalled)
		return true;
	const int mDs = HookIatRegOpenKeyEx(GetModuleHandleA("dsound.dll"),
	                                    &HkDsoundRegOpenKeyExA, &g_origDsoundRegOpenKeyExA,
	                                    &HkDsoundRegOpenKeyExW, &g_origDsoundRegOpenKeyExW);
	const int mAs = HookIatRegOpenKeyEx(GetModuleHandleA("AudioSes.dll"),
	                                    nullptr, nullptr,
	                                    &HkAudioSesRegOpenKeyExW, &g_origAudioSesRegOpenKeyExW);
	const int mMm = HookIatRegOpenKeyEx(GetModuleHandleA("MMDevApi.dll"),
	                                    nullptr, nullptr,
	                                    &HkMmDevRegOpenKeyExW, &g_origMmDevRegOpenKeyExW);
	if (mDs || mAs || mMm) {
		g_dsoundAplInstalled = true;
		LogInfo("DsoundAplCache: hooked dsound(A=%d W=%d) AudioSes(W=%d) MMDevApi(W=%d)",
		        (mDs & 1) ? 1 : 0, (mDs & 2) ? 1 : 0, (mAs & 2) ? 1 : 0, (mMm & 2) ? 1 : 0);
		return true;
	}
	return false;
}

namespace {

using VehSetEnvMapCoeffFn = void(__thiscall *)(void *self, float coeff);
VehSetEnvMapCoeffFn g_origVehSetEnvMapCoeff = nullptr;
bool                g_vehEnvCacheInstalled  = false;

struct VehEnvSlot {
	const void *clump    = nullptr;
	const void *atomHead = nullptr;
	int32_t     coeffInt = -0x7FFFFFFF;
};
constexpr uint32_t kVehEnvSlots = 256u;
VehEnvSlot g_vehEnvCache[kVehEnvSlots]{};

void __fastcall HkVehSetEnvMapCoeff(void *self, void *, float coeff)
{
	if (!self || !g_origVehSetEnvMapCoeff)
		return;
	const void *clump = *reinterpret_cast<const void *const *>(reinterpret_cast<const uint8_t *>(self) + 0x1Cu);
	if (!clump)
		return;
	const int32_t coeffInt = static_cast<int32_t>(floorf(coeff * 1000.0f));
	const void *atomHead = *reinterpret_cast<const void *const *>(reinterpret_cast<const uint8_t *>(clump) + 0x14u);
	uint32_t h = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(clump) >> 4u);
	h ^= h >> 16u; h *= 0x85EBCA6Bu; h ^= h >> 13u;
	VehEnvSlot &slot = g_vehEnvCache[h & (kVehEnvSlots - 1u)];
	if (slot.clump == clump && slot.atomHead == atomHead && slot.coeffInt == coeffInt)
		return;
	slot.clump    = clump;
	slot.atomHead = atomHead;
	slot.coeffInt = coeffInt;
	g_origVehSetEnvMapCoeff(self, coeff);
}

} // namespace

bool InstallVehEnvMapCoeffCache()
{
	if (g_vehEnvCacheInstalled)
		return true;
	if (!IsGta10US())
		return false;
	static constexpr uintptr_t kVehSetEnvMapCoeffAddr = 0x004C9800u;
	static constexpr uint8_t kExpect[11] = {
		0xD9, 0x44, 0x24, 0x04, 0x56, 0xD8, 0x0D, 0x4C, 0x8C, 0x85, 0x00
	};
	const auto *p = reinterpret_cast<const uint8_t *>(kVehSetEnvMapCoeffAddr);
	if (!IsReadableRange(p, sizeof(kExpect)) || memcmp(p, kExpect, sizeof(kExpect)) != 0)
		return false;
	if (!PatchTrampoline(kVehSetEnvMapCoeffAddr, 5u, kExpect,
	                     reinterpret_cast<void *>(&HkVehSetEnvMapCoeff),
	                     reinterpret_cast<void **>(&g_origVehSetEnvMapCoeff)))
		return false;
	g_vehEnvCacheInstalled = true;
	LogInfo("VehEnvMapCoeffCache: active on CVehicleModelInfo::SetEnvMapCoeff (0x4C9800)");
	return true;
}

namespace {

using GetBeatInfoFn    = void *(__thiscall *)(void *self, uint32_t trackId);
using GtaOpNewFn       = void *(__cdecl *)(size_t size);
using FxPrimBpRenderFn = void(__thiscall *)(void *self, void *cam, uint32_t a2, float a3, uint32_t bHeatHaze);

GetBeatInfoFn    g_origGetBeatInfo    = nullptr;
FxPrimBpRenderFn g_origFxPrimBpRender = nullptr;
bool             g_beatFxInstalled    = false;

constexpr uint32_t kBeatInfoBytes = 0x1F84u;
constexpr uint32_t kBeatCacheN    = 8u;
struct BeatCacheSlot {
	void    *loader  = nullptr;
	uint32_t trackId = 0xFFFFFFFFu;
	uint32_t age     = 0u;
	bool     valid   = false;
	bool     isNull  = false;
	uint8_t *data    = nullptr;
};
BeatCacheSlot g_beatCache[kBeatCacheN]{};
uint32_t      g_beatAge = 0u;

void *__fastcall HkGetBeatInfo(void *self, void *, uint32_t trackId)
{
	if (!self || !g_origGetBeatInfo) return nullptr;
	for (uint32_t i = 0; i < kBeatCacheN; ++i) {
		auto &s = g_beatCache[i];
		if (s.valid && s.loader == self && s.trackId == trackId) {
			s.age = ++g_beatAge;
			if (s.isNull || !s.data) return nullptr;
			void *copy = reinterpret_cast<GtaOpNewFn>(0x0082119Au)(kBeatInfoBytes);
			if (copy) memcpy(copy, s.data, kBeatInfoBytes);
			return copy;
		}
	}
	void *res = g_origGetBeatInfo(self, trackId);
	uint32_t victim = 0u;
	for (uint32_t i = 0; i < kBeatCacheN; ++i) {
		if (!g_beatCache[i].valid) { victim = i; break; }
		if (g_beatCache[i].age < g_beatCache[victim].age) victim = i;
	}
	auto &dst = g_beatCache[victim];
	if (res) {
		if (!dst.data) dst.data = static_cast<uint8_t *>(HeapAlloc(GetProcessHeap(), 0, kBeatInfoBytes));
		if (dst.data) {
			memcpy(dst.data, res, kBeatInfoBytes);
			dst.loader = self; dst.trackId = trackId; dst.age = ++g_beatAge; dst.valid = true; dst.isNull = false;
		}
	} else {
		dst.loader = self; dst.trackId = trackId; dst.age = ++g_beatAge; dst.valid = true; dst.isNull = true;
	}
	return res;
}

void __fastcall HkFxPrimBpRender(void *self, void *, void *cam, uint32_t a2, float a3, uint32_t bHeatHaze)
{
	if (!self || *reinterpret_cast<const int32_t *>(reinterpret_cast<const uint8_t *>(self) + 0x28u) == 0)
		return;
	g_origFxPrimBpRender(self, cam, a2, a3, bHeatHaze);
}

} // namespace

bool InstallBeatInfoAndFxOpt()
{
	if (g_beatFxInstalled) return true;
	if (!IsGta10US()) return false;
	static constexpr uintptr_t kGetBeatInfoAddr   = 0x004E0A70u;
	static constexpr uint8_t   kBeatExpect[7]     = { 0x6A, 0xFF, 0x68, 0x7B, 0xBF, 0x83, 0x00 };
	static constexpr uintptr_t kFxPrimBpAddr      = 0x004A2C40u;
	static constexpr uint8_t   kFxExpect[6]       = { 0x81, 0xEC, 0xE8, 0x01, 0x00, 0x00 };
	const bool okBeat = PatchTrampoline(kGetBeatInfoAddr, 7u, kBeatExpect, reinterpret_cast<void *>(&HkGetBeatInfo), reinterpret_cast<void **>(&g_origGetBeatInfo));
	const bool okFx   = PatchTrampoline(kFxPrimBpAddr, 6u, kFxExpect, reinterpret_cast<void *>(&HkFxPrimBpRender), reinterpret_cast<void **>(&g_origFxPrimBpRender));
	// Disable dead PS2 CLoadMonitor QPC storm & 2003 RenderWare CRT qsort triangle sort (kills 120ms streaming freezes!).
	static constexpr uint8_t kLmStartEx[8] = { 0x56, 0x8B, 0xF1, 0xE8, 0x28, 0x4A, 0x02, 0x00 }, kLmStopEx[8] = { 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x0C, 0x8B, 0xF1 };
	static constexpr uint8_t kSort1Ex[10]  = { 0xB8, 0xAB, 0xAA, 0xAA, 0xAA, 0x68, 0xA0, 0x67, 0x75, 0x00 };
	static constexpr uint8_t kSort2Ex[12]  = { 0x75, 0x1E, 0xB8, 0xAB, 0xAA, 0xAA, 0xAA, 0x68, 0xA0, 0x67, 0x75, 0x00 };
	static constexpr uint8_t kRet4[3] = { 0xC2, 0x04, 0x00 }, kRet0[1] = { 0xC3 }, kJmp1E[2] = { 0xEB, 0x1E };
	int okLm = 0, okTriSort = 0;
	if (IsReadableRange(reinterpret_cast<const void *>(0x0053D050u), 8) && memcmp(reinterpret_cast<const void *>(0x0053D050u), kLmStartEx, 8) == 0 && PatchBytes(0x0053D050u, nullptr, kRet4, 3)) ++okLm;
	if (IsReadableRange(reinterpret_cast<const void *>(0x0053D070u), 8) && memcmp(reinterpret_cast<const void *>(0x0053D070u), kLmStopEx, 8) == 0 && PatchBytes(0x0053D070u, nullptr, kRet4, 3)) ++okLm;
	if (IsReadableRange(reinterpret_cast<const void *>(0x00756770u), 10) && memcmp(reinterpret_cast<const void *>(0x00756770u), kSort1Ex, 10) == 0 && PatchBytes(0x00756770u, nullptr, kRet0, 1)) ++okTriSort;
	if (IsReadableRange(reinterpret_cast<const void *>(0x00756C51u), 12) && memcmp(reinterpret_cast<const void *>(0x00756C51u), kSort2Ex, 12) == 0 && PatchBytes(0x00756C51u, nullptr, kJmp1E, 2)) ++okTriSort;
	g_beatFxInstalled = okBeat || okFx || okLm > 0 || okTriSort > 0;
	if (g_beatFxInstalled)
		LogInfo("BeatInfoAndFxOpt: active (Beat=%d Fx=%d LoadMon=%d/2 TriSort=%d/2)",
		        okBeat ? 1 : 0, okFx ? 1 : 0, okLm, okTriSort);
	return g_beatFxInstalled;
}

} // namespace mc::sim

// SPDX-License-Identifier: CC-BY-NC-SA-4.0
#include <cstddef>
#include <cstdio>
#include "core/config.h"
#include "gfx/native_d3d9.h"

int main()
{
	const mc::Config defaults{};
	if (defaults.telemetry || defaults.autoHitchReport) {
		puts("FAIL automatic reporting enabled without consent");
		return 1;
	}
	using namespace mc::gfx;
	NativeD3D9State state{};
	if (defaults.nativeD3D9 || state.selected) return 2;
	state.selected = true;
	if (state.OnCreated(false, true) != NativeAction::None ||
	    state.OnCreated(true, false) != NativeAction::None) return 3;
	if (state.OnCreated(true, true) != NativeAction::Install) return 4;
	if (state.OnCreated(false, false) != NativeAction::None ||
	    state.OnCreated(true, true) != NativeAction::Rebind) return 5;
	puts("PASS native D3D9 failure, retry, recreation and opt-in defaults");
	return 0;
}

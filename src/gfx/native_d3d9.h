// SPDX-License-Identifier: CC-BY-NC-SA-4.0
#pragma once

namespace mc::gfx {

enum class NativeAction { None, Install, Rebind };

// Only the owner of g_mainSlotBusy may change the backend. Native devices have no proxy Release callback.
struct NativeD3D9State {
	bool selected = false;
	bool ready = false;

	NativeAction OnCreated(bool success, bool hasDevice)
	{
		if (!selected || !success || !hasDevice) return NativeAction::None;
		if (ready) return NativeAction::Rebind;
		ready = true;
		return NativeAction::Install;
	}
};

} // namespace mc::gfx

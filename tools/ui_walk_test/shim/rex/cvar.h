// tools/ui_walk_test: the options as plain variables
#pragma once
namespace rex::cvar { enum class Lifecycle { kInitOnly }; struct Nothing { int lifecycle(Lifecycle) { return 0; } }; }
#define REXCVAR_DEFINE_BOOL(name, value, category, text) bool g_cvar_##name = value; [[maybe_unused]] static int name##_made = rex::cvar::Nothing{}
#define REXCVAR_GET(name) g_cvar_##name
#define REXCVAR_DECLARE(type, name) extern type g_cvar_##name

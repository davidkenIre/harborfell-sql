#pragma once

// The version baked in from version.json. Kept behind a function in its own translation unit
// so the per-build version bump recompiles one tiny file rather than everything.
const wchar_t* AppVersion();

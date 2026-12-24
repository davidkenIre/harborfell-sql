#include "AppVersion.h"

#include "Version.h"  // generated into the build tree by cmake/Version.cmake

const wchar_t* AppVersion() { return SQC_VERSION_WSTRING; }

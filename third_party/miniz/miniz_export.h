// Export macro placeholder for the vendored static build - upstream miniz
// generates this file with its CMake (for shared-library symbol export); under
// static linking, leaving them all empty is fine.
#pragma once

#define MINIZ_EXPORT
#define MINIZ_NO_EXPORT
#define MINIZ_DEPRECATED

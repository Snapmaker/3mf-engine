#pragma once

#if defined(_WIN32)
#if defined(U1C_SHARED_EXPORTS)
#define U1C_API __declspec(dllexport)
#else
#define U1C_API
#endif
#define U1C_CALL __cdecl
#else
#define U1C_API __attribute__((visibility("default")))
#define U1C_CALL
#endif

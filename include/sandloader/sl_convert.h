/* C ABI of SandLoaderConvert.dll, the optional NativeAOT asset-conversion bridge (converter/,
 * docs/conversion.md). Keep converter/Exports.cs in sync; bump SL_CONVERT_ABI when an export, kind or value changes.
 * All exports are cdecl, take no handles and keep no per-thread state. sl_convert calls are serialized by the
 * bridge; an output buffer belongs to the caller until it passes it to sl_convert_free. The bridge is never
 * unloaded once loaded (a NativeAOT runtime cannot be). */
#pragma once
#include <stdint.h>

#ifndef SL_CONVERT_API
#define SL_CONVERT_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define SL_CONVERT_ABI 2u /* 2: kinds 7-11 (YBN, YMAP, YTYP, YNV, YND) */

/* kind: the resource format, by file extension. */
#define SL_CONVERT_YTD 1u
#define SL_CONVERT_YDR 2u
#define SL_CONVERT_YDD 3u
#define SL_CONVERT_YFT 4u
#define SL_CONVERT_YCD 5u
#define SL_CONVERT_YPT 6u /* accepted; FiveFury.NET has no YPT support, so always unchanged with a message */
/* Same RSC7 version in both editions (YCD 46 as well); the bridge tells them apart from the content and returns
 * unchanged for a file that already is the target edition. */
#define SL_CONVERT_YBN 7u /* 43; edition from the bound header word */
#define SL_CONVERT_YMAP                                                                                                \
    8u /* 2; edition from the embedded CEntityDef/CMloInstanceDef struct info (Enhanced adds padding0) */
#define SL_CONVERT_YTYP 9u /* 2; same, plus the archetype structs; a file without them is unchanged */
#define SL_CONVERT_YNV 10u /* 2; edition from the navmesh header word */
#define SL_CONVERT_YND 11u /* 1; edition from the path region header word */

/* target: the game edition to write. */
#define SL_CONVERT_LEGACY 0u
#define SL_CONVERT_ENHANCED 1u

/* sl_convert results. */
#define SL_CONVERT_CONVERTED 1 /* *out/*out_size receive the RSC7 file written for target */
#define SL_CONVERT_UNCHANGED 0 /* already the target edition, or not convertible; error receives the reason */
#define SL_CONVERT_ERROR (-1)  /* error receives a NUL-terminated UTF-8 message */

/* Returns SL_CONVERT_ABI of the bridge; the caller rejects any other value without calling sl_convert. */
SL_CONVERT_API uint32_t __cdecl sl_convert_abi(void);
/* Converts one complete RSC7 file (data/size). Adding a kind or changing the meaning of a value bumps SL_CONVERT_ABI, so a
 * bridge from another build is rejected at load instead of failing per file. *out and *out_size are always written (NULL/0 unless converted).
 * error may be NULL when error_capacity is 0; messages are truncated to error_capacity-1 bytes and NUL-terminated. */
SL_CONVERT_API int32_t __cdecl sl_convert(uint32_t kind, uint32_t target, const uint8_t* data, uint64_t size,
                                          uint8_t** out, uint64_t* out_size, char* error, uint32_t error_capacity);
/* Releases an *out buffer returned by sl_convert; NULL is ignored. */
SL_CONVERT_API void __cdecl sl_convert_free(uint8_t* p);

typedef uint32_t(__cdecl* sl_convert_abi_fn)(void);
typedef int32_t(__cdecl* sl_convert_fn)(uint32_t, uint32_t, const uint8_t*, uint64_t, uint8_t**, uint64_t*, char*,
                                        uint32_t);
typedef void(__cdecl* sl_convert_free_fn)(uint8_t*);

#ifdef __cplusplus
}
#define SL_CONVERT_STATIC_ASSERT static_assert
#else
#define SL_CONVERT_STATIC_ASSERT _Static_assert
#endif
/* The managed side (converter/Exports.cs) declares exactly these widths for an x64 process. */
SL_CONVERT_STATIC_ASSERT(sizeof(void*) == 8, "SandLoaderConvert is x64 only");
SL_CONVERT_STATIC_ASSERT(sizeof(uint32_t) == 4 && sizeof(int32_t) == 4 && sizeof(uint64_t) == 8,
                         "fixed-width ABI integers");
SL_CONVERT_STATIC_ASSERT(sizeof(char) == 1 && sizeof(uint8_t) == 1, "byte-sized error and data buffers");
SL_CONVERT_STATIC_ASSERT(SL_CONVERT_YPT == 6u && SL_CONVERT_YND == 11u && SL_CONVERT_ENHANCED == 1u,
                         "kind/target values are part of the ABI");

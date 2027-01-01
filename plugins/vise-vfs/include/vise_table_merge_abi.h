#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#  define VISE_TMG_CALL __cdecl
#  if defined(VISE_TABLE_MERGE_EXPORTS)
#    define VISE_TMG_API __declspec(dllexport)
#  else
#    define VISE_TMG_API
#  endif
#else
#  define VISE_TMG_CALL
#  define VISE_TMG_API __attribute__((visibility("default")))
#endif

/* abi_version of a vise_table_merge_request_v1 (vise_table_merge_run_v1). */
#define VISE_TABLE_MERGE_ABI_VERSION 1u
/* abi_version of a vise_table_merge_request_v2 (vise_table_merge_run_v2). */
#define VISE_TABLE_MERGE_ABI_VERSION_2 2u

typedef struct vise_table_merge_pkg_v1 {
    const char* package_id_utf8;
    const char* tables_dir_utf8;
} vise_table_merge_pkg_v1;

/* level: 0 = info, 1 = warn, 2 = error */
typedef void (VISE_TMG_CALL *vise_table_merge_log_fn)(
    void* user,
    int32_t level,
    const char* message_utf8);

typedef struct vise_table_merge_request_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    const char* title_root_utf8;
    const char* out_dir_utf8;
    const char* table_paths_dir_utf8;
    const char* label_utf8;
    const vise_table_merge_pkg_v1* packages;
    size_t package_count;
    int32_t enable_table_merge;
    int32_t had_tables_served;
    vise_table_merge_log_fn log_fn;
    void* log_user;
} vise_table_merge_request_v1;

typedef struct vise_table_merge_result_v1 {
    uint32_t struct_size;
    int32_t tables_served;
    int32_t table_paths_served;
    int32_t published_ok;
} vise_table_merge_result_v1;

/* v2: the v1 fields in the same order, then the ones v2 adds. A helper without the
 * vise_table_merge_run_v2 export serves none of them; run_v1 is unchanged. */
typedef struct vise_table_merge_request_v2 {
    uint32_t struct_size;
    uint32_t abi_version; /* VISE_TABLE_MERGE_ABI_VERSION_2 */
    const char* title_root_utf8;
    const char* out_dir_utf8;
    const char* table_paths_dir_utf8;
    const char* label_utf8;
    const vise_table_merge_pkg_v1* packages;
    size_t package_count;
    int32_t enable_table_merge;
    int32_t had_tables_served;
    vise_table_merge_log_fn log_fn;
    void* log_user;
    /* packages/<id>/entries/ (vise.stock_entries.v1): stock entries read from the title's
     * archives and written under their new keys to entries_out_dir_utf8. tables_dir_utf8
     * of each item is the package's entries/ folder. */
    const vise_table_merge_pkg_v1* entry_packages;
    size_t entry_package_count;
    const char* entries_out_dir_utf8;
    int32_t enable_stock_entries;
    int32_t had_entries_served;
} vise_table_merge_request_v2;

typedef struct vise_table_merge_result_v2 {
    uint32_t struct_size;
    int32_t tables_served;
    int32_t table_paths_served;
    int32_t published_ok;
    int32_t entries_served;
} vise_table_merge_result_v2;

typedef int32_t (VISE_TMG_CALL *vise_table_merge_run_v1_fn)(
    const vise_table_merge_request_v1* request,
    vise_table_merge_result_v1* out_result);

typedef int32_t (VISE_TMG_CALL *vise_table_merge_run_v2_fn)(
    const vise_table_merge_request_v2* request,
    vise_table_merge_result_v2* out_result);

typedef void (VISE_TMG_CALL *vise_table_merge_reset_cache_v1_fn)(void);

VISE_TMG_API int32_t VISE_TMG_CALL vise_table_merge_run_v1(
    const vise_table_merge_request_v1* request,
    vise_table_merge_result_v1* out_result);

VISE_TMG_API int32_t VISE_TMG_CALL vise_table_merge_run_v2(
    const vise_table_merge_request_v2* request,
    vise_table_merge_result_v2* out_result);

VISE_TMG_API void VISE_TMG_CALL vise_table_merge_reset_cache_v1(void);

#ifdef __cplusplus
}
#endif
